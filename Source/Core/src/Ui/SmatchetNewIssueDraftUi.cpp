#include "SmatchetGridUiSupport.h"
#include "SmatchetNewIssueDraftUi_detail.h"

#include "AppController.h"
#include "ClipboardImagePure.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "DraftStore.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "Ui/NewIssueDraftBuffers.h"
#include "Ui/NewIssueDraftPure.h"
#include "Ui/PendingActionSubmitAsync.h"
#include "Ui/SmatchetAttachmentChips.h"
#include "Ui/SmatchetComposerAssist.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetNewIssueDraftFields.h"
#include "ProjectResolver.h"
#include "Sync/QueueCreateOfflineAsync.h"
#include "TrackerGridFieldDisplay.h"
#include "TrackerHttpUtils.h"
#include "SmatchetFieldRender.h"
#include "SmatchetProjectPicker.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/GuardedFutureGet.h"
#include "SmatchetLocalization.h"
#include "SmatchetTheme.h"
#include "Ui/SmatchetRequiredMark.h"
#include "SmatchetToast.h"
#include "StringUtil.h"
#include "TicketFieldEditor.h"
#include "TicketGridModel.h"
#include "Tracker/ParentHierarchyPure.h"
#include "Tracker/TrackerLabelsEditor.h"

#include "imgui.h"
#include "imgui_internal.h"
#include <nlohmann/json.hpp>
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui
#include <ghc/filesystem.hpp>
#include <algorithm>
#include <string>
#include <thread>
#include <vector>
#include <unordered_set>

using namespace SmatchetNewIssueDraft;

namespace {

// The banner a Create with empty required fields raises; ClearMissingMark keeps it in step as they fill.
constexpr char kMissingRequiredBanner[] = "Missing required fields: ";
constexpr std::size_t kMissingRequiredBannerLen = sizeof(kMissingRequiredBanner) - 1U;

// Id of the draft text input (summary, description, other free-text fields) that last held the
// caret. Item ids are stable across frames, so the key reader can tell before the row draws
// whether the active item is one of this row's text fields.
ImGuiID s_draftTextActiveId = 0;
ImGuiID s_summaryInputId = 0;
// The field texts the running create sent. A field that holds other text when it finishes is the next issue, already
// being typed.
std::unordered_map<std::string, std::string> s_sentFields;

const std::string& SentRowText(const std::string& fieldId) {
    static const std::string s_none;
    const auto it = s_sentFields.find(fieldId);
    return it != s_sentFields.end() ? it->second : s_none;
}
// The row stayed open for the next issue: put the caret in its summary on the next draw, if nobody types elsewhere.
bool s_focusSummaryForNextIssue = false;
// Esc in a draft field with text in the draft asks before discarding. The key reader runs before
// the Id cell, so it leaves this set and the Id cell opens the popup inside its own id stack.
bool s_openDiscardConfirmPending = false;
smatchet::ui::DialogScopeState s_discardQuestion;
// The row's files still being prepared, the ones that failed, and the chip labels. The ready files are the draft's
// own StagedAttachments.
smatchet::ui::AttachmentChipStrip s_rowChips;

// Every way to send the row (Create, Enter, Ctrl+Enter, Queue offline) waits while a file is still being prepared: the
// send would leave it behind.
bool RowFilesPreparing() { return smatchet::ui::AnyChipPreparing(s_rowChips); }

const char* WaitPreparingText() {
    return SmatchetLocalization::T("attachments.wait_preparing", "Wait until the files are ready");
}

// The "wait" banner a refused send left goes once there is nothing left to wait for.
void ClearWaitBannerWhenReady(UiDrawSession& d) {
    if (!d.gridEditError.empty() && !RowFilesPreparing() && d.gridEditError == WaitPreparingText()) {
        d.gridEditError.clear();
    }
}

// The text each draft edit buffer held when it was created. FieldValues cannot stand in for it:
// a plain text field copies its buffer into FieldValues on every keystroke.
std::unordered_map<std::string, std::string> s_draftEditSeeds;

// "Create another": the fields the row took over from the issue before. Not typed, but kept with what is typed next.
std::unordered_set<std::string> s_carriedOverFields;

// Kept field texts (RestoreNewIssueRowDraft) whose input has not drawn yet, such as a column the view
// does not show. EnsureDraftEditBuf puts each into its buffer when it makes that buffer; until then the
// text still counts as typed and is still kept.
std::unordered_map<std::string, std::string> s_rowDraftPending;
// Typed texts whose field has since become a dropdown (RetireDraftTextInput): still typed, and kept, until another
// value is picked there.
std::unordered_map<std::string, std::string> s_rowRetiredTexts;

// The user put this text in the field: it is not blank and differs from the text the field opened with.
bool RowFieldTextTyped(const std::string& fieldId, const std::string& live) {
    if (TrimCopy(live).empty()) {
        return false;
    }
    const auto seeded = s_draftEditSeeds.find(fieldId);
    return seeded == s_draftEditSeeds.end() || seeded->second != live;
}

// Calls fn(fieldId, text) for each field text the user put in, drawn or still pending.
template <typename Fn> void ForEachTypedRowField(const UiDrawSession& d, Fn&& fn) {
    for (const auto& kv : d.newIssueDraftEditBufs) {
        if (kv.second.empty()) {
            continue;
        }
        const std::string live(kv.second.c_str());
        if (RowFieldTextTyped(kv.first, live)) {
            fn(kv.first, live);
        }
    }
    for (const auto& kv : s_rowDraftPending) {
        if (d.newIssueDraftEditBufs.count(kv.first) == 0 && !TrimCopy(kv.second).empty()) {
            fn(kv.first, kv.second);
        }
    }
    for (const auto& kv : s_rowRetiredTexts) {
        const auto value = d.newIssueDraft.FieldValues.find(kv.first);
        if (value != d.newIssueDraft.FieldValues.end() && value->second == kv.second && !TrimCopy(kv.second).empty()) {
            fn(kv.first, kv.second);
        }
    }
}

// Esc asks before discarding when the user typed anything: the summary, the description or
// staged attachments (NewIssueDraftHasUserContent), or any other free-text field whose live
// text differs from the text it opened with.
bool DraftHasTypedText(const UiDrawSession& d) {
    if (NewIssueDraftHasUserContent(d)) {
        return true;
    }
    bool typed = false;
    ForEachTypedRowField(d, [&typed](const std::string&, const std::string&) { typed = true; });
    return typed;
}

// What is typed in the row is kept in the draft store (DraftStore.h), so a view change (which closes the
// row), a restart or a crash does not lose it (INPUT_UX_AUDIT.md #51); "+ New Issue" brings it back. The
// kept text is a small JSON object: the project, the issue type and the typed field texts. Picks in the
// row's other dropdowns and staged attachments are not kept. One row at a time, so one entry per tracker
// connection: the project and type it holds belong to that connection.
constexpr const char* kNewIssueRowDraftSurface = "newissue.row";
// Set when a create of the kept text failed in a way that may still have created the issue.
constexpr const char* kNewIssueRowMaybeCreatedSurface = "newissue.row.maybe_created";

// Whether the open row is kept, decided at its first frame. A row opened for typing ("+ New Issue" in the
// header or in the grid, both of which ask for the caret in the summary) is kept; a row the offline queue
// loaded ("Open as draft") is not, since the queue holds that one.
enum class RowDraftKeep { Undecided, Kept, NotKept };
RowDraftKeep s_rowDraftKeep = RowDraftKeep::Undecided;
// The scope of the open row, kept or not: the connection focused at its first frame.
std::string s_rowDraftScope;
// The tracker site the open row was started on (its cache key), kept or not. Its project, type and people belong to
// that site, so the row is locked while another site is active (#3178). A row opened before a tracker was set up takes
// the first one set up.
std::string s_rowSiteKey;
// The pane the row was opened in, the only one that draws it, and whether that pane last showed another site
// (FollowNewIssueRowPane).
std::string s_rowPaneId;
bool s_rowPaneShowsOtherSite = false;
// The scope of a create still running for a kept row the user has since closed; its result settles it.
std::string s_rowDraftClosedInFlightScope;
// What that row held: the next issue ("Create another"), kept once the sent one exists and empty when no text was
// changed since the send, and the whole row, kept when the sent one was refused.
std::string s_rowClosedNextIssue;
std::string s_rowClosedText;
// The entry was marked "may have been created" before the running create started, so a definite refusal of this one
// leaves the mark.
bool s_rowMarkedBeforeSend = false;
// The running future saves the row to the offline queue ("Queue offline"), and creates nothing.
bool s_rowSavingToQueue = false;
// The issue type was picked for another project: its name waits here for the new project's catalog, which gives the id
// (ResolveCarriedType).
bool s_rowTypeCarried = false;
// What was last handed to the draft store, and whether a row text input changed since.
std::string s_rowDraftSynced;
bool s_rowDraftStored = false; // the store took it; text over its size limit it does not
std::string s_rowDraftSyncedProject;
std::string s_rowDraftSyncedTypeId;
std::string s_rowDraftSyncedTypeName;
bool s_rowDraftDirty = false;

std::string RowDraftScopeForSite(const std::string& siteKey) {
    return siteKey.empty() ? std::string("grid") : "grid|" + siteKey;
}

// `nextIssueOnly`: without the sent summary and description. Empty when no field holds other text than the running
// create sent; else the unchanged fields come along, as "Create another" carries them over.
std::string BuildRowDraftText(const UiDrawSession& d, bool nextIssueOnly = false) {
    nlohmann::json fields = nlohmann::json::object();
    std::vector<std::string> carried(s_carriedOverFields.begin(), s_carriedOverFields.end());
    ForEachTypedRowField(d, [&](const std::string& fieldId, const std::string& text) {
        if (!nextIssueOnly || text != SentRowText(fieldId)) {
            fields[fieldId] = text;
        } else if (fieldId != "summary" && fieldId != "description") {
            carried.push_back(fieldId);
        }
    });
    if (fields.empty()) {
        return std::string(); // nothing typed: erases the kept entry
    }
    for (const std::string& fieldId : carried) {
        const auto buf = d.newIssueDraftEditBufs.find(fieldId);
        if (buf != d.newIssueDraftEditBufs.end() && !TrimCopy(buf->second.c_str()).empty()) {
            fields[fieldId] = buf->second.c_str();
        }
        const auto unseen = s_rowDraftPending.find(fieldId); // no column shows it
        if (buf == d.newIssueDraftEditBufs.end() && unseen != s_rowDraftPending.end()) {
            fields[fieldId] = unseen->second;
        }
    }
    nlohmann::json j = nlohmann::json::object();
    j["project"] = d.newIssueDraft.ProjectKey;
    j["issuetype_id"] = d.newIssueDraft.IssueTypeId;
    j["issuetype_name"] = d.newIssueDraft.IssueTypeName;
    j["fields"] = std::move(fields);
    // Typed bytes need not be valid UTF-8; replace keeps dump() from throwing on them.
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

void EraseKeptRowDraft(const std::string& scope) {
    if (scope.empty()) {
        return;
    }
    smatchet::drafts::Erase(kNewIssueRowDraftSurface, scope);
    smatchet::drafts::Erase(kNewIssueRowMaybeCreatedSurface, scope);
    if (scope == s_rowDraftScope) {
        s_rowDraftSynced.clear();
        s_rowDraftDirty = true; // an open kept row puts its own text back at the next sync
    }
}

// The description box's composer (Template picker, Ctrl+P preview, people popup). Session-only; reset when the row
// closes.
smatchet::ui::composer::ComposerAssistState s_rowComposer;

// The row closed: its entry (if any) stays as it is, and the next row decides afresh. The composer goes with it here,
// not when a closed row draws: the queue's "Open as draft" closes and reopens the row between two draws.
void ResetRowDraftKeep() {
    smatchet::ui::composer::Reset(s_rowComposer);
    s_rowDraftKeep = RowDraftKeep::Undecided;
    s_rowDraftScope.clear();
    s_rowSiteKey.clear();
    s_rowPaneId.clear();
    s_rowPaneShowsOtherSite = false;
    s_rowDraftSynced.clear();
    s_rowDraftStored = false;
    s_rowDraftSyncedProject.clear();
    s_rowDraftSyncedTypeId.clear();
    s_rowDraftSyncedTypeName.clear();
    s_rowDraftDirty = false;
    s_rowDraftPending.clear();
    s_rowRetiredTexts.clear();
    s_rowTypeCarried = false;
    s_carriedOverFields.clear();
    s_focusSummaryForNextIssue = false;
}

// The user discarded the row, or it was created or queued: the kept entry goes with it.
void EraseOpenRowDraftAndReset() {
    if (s_rowDraftKeep == RowDraftKeep::Kept) {
        EraseKeptRowDraft(s_rowDraftScope);
    }
    ResetRowDraftKeep();
}

// Once per frame while the row is up. Builds the text only when a row input changed, or the project or
// type did, and calls the store only when the text changed. Not while a create runs: its result settles it.
void SyncNewIssueRowDraft(const UiDrawSession& d) {
    if (s_rowDraftKeep != RowDraftKeep::Kept || d.newIssueCreateInFlight) {
        return;
    }
    const IssueDraft& draft = d.newIssueDraft;
    const bool headerChanged = draft.ProjectKey != s_rowDraftSyncedProject ||
                               draft.IssueTypeId != s_rowDraftSyncedTypeId ||
                               draft.IssueTypeName != s_rowDraftSyncedTypeName;
    if (!s_rowDraftDirty && !headerChanged) {
        return;
    }
    s_rowDraftDirty = false;
    s_rowDraftSyncedProject = draft.ProjectKey;
    s_rowDraftSyncedTypeId = draft.IssueTypeId;
    s_rowDraftSyncedTypeName = draft.IssueTypeName;
    std::string text = BuildRowDraftText(d);
    if (text != s_rowDraftSynced) {
        s_rowDraftSynced = std::move(text);
        s_rowDraftStored = smatchet::drafts::Put(kNewIssueRowDraftSurface, s_rowDraftScope, s_rowDraftSynced);
        if (s_rowDraftSynced.empty()) {
            // Nothing kept any more, so nothing a later draft could be mistaken for.
            smatchet::drafts::Erase(kNewIssueRowMaybeCreatedSurface, s_rowDraftScope);
        }
    }
}

// A create of the kept text starts. The app can close or crash before its result is read, so the entry says "may have
// been created" from here on; the result takes the mark back or erases the entry (#3255).
void MarkRowDraftSending(const UiDrawSession& d) {
    s_rowMarkedBeforeSend = false;
    if (s_rowDraftKeep != RowDraftKeep::Kept) {
        return;
    }
    s_rowDraftDirty = true;
    SyncNewIssueRowDraft(d); // the caller has not raised newIssueCreateInFlight yet
    if (s_rowDraftSynced.empty() || !s_rowDraftStored) {
        return; // no kept text the mark could be about
    }
    smatchet::drafts::DraftEntry mark;
    s_rowMarkedBeforeSend = smatchet::drafts::Get(kNewIssueRowMaybeCreatedSurface, s_rowDraftScope, mark);
    smatchet::drafts::Put(kNewIssueRowMaybeCreatedSurface, s_rowDraftScope, "1");
}

// Puts a kept entry back over the freshly seeded row. The kept field texts wait in s_rowDraftPending until
// their inputs draw; each field's seed stays the text it opened with, so the kept text counts as typed (Esc
// asks, the entry stays kept). A malformed entry is erased and ignored.
void RestoreNewIssueRowDraft(UiDrawSession& d) {
    smatchet::drafts::DraftEntry kept;
    if (!smatchet::drafts::Get(kNewIssueRowDraftSurface, s_rowDraftScope, kept)) {
        return;
    }
    std::string parseErr;
    const nlohmann::json j = smatchet::json_safe::ParseBounded(kept.Text, parseErr);
    const bool shaped = parseErr.empty() && j.is_object() && j.contains("fields") && j["fields"].is_object();
    if (!shaped) {
        LOG_WARN("new issue: the kept draft could not be read (%s); dropped",
                 parseErr.empty() ? "unexpected shape" : parseErr.c_str());
        EraseKeptRowDraft(s_rowDraftScope);
        return;
    }
    const auto readString = [&j](const char* key) {
        const auto it = j.find(key);
        return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    IssueDraft& draft = d.newIssueDraft;
    const std::string project = readString("project");
    if (!project.empty()) {
        draft.ProjectKey = project;
        if (draft.FieldValues.count("project") != 0) {
            draft.FieldValues["project"] = project;
        }
    }
    const std::string typeId = readString("issuetype_id");
    const std::string typeName = readString("issuetype_name");
    if (!typeId.empty() || !typeName.empty()) {
        draft.IssueTypeId = typeId;
        draft.IssueTypeName = typeName;
        // The type dropdown reads its selection from here, as the queue's "Open as draft" sets it.
        if (draft.FieldValues.count("issuetype") != 0) {
            draft.FieldValues["issuetype"] = typeId.empty() ? typeName : typeId;
        }
    }
    const nlohmann::json& fields = j["fields"];
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (it.value().is_string()) {
            s_rowDraftPending[it.key()] = it.value().get<std::string>();
        }
    }
    s_rowDraftSynced = kept.Text;
    s_rowDraftStored = true;
    s_rowDraftSyncedProject = draft.ProjectKey;
    s_rowDraftSyncedTypeId = draft.IssueTypeId;
    s_rowDraftSyncedTypeName = draft.IssueTypeName;
    smatchet::drafts::DraftEntry maybeCreated;
    if (smatchet::drafts::Get(kNewIssueRowMaybeCreatedSurface, s_rowDraftScope, maybeCreated)) {
        d.gridEditError = SmatchetLocalization::T(
            "newissue.draft_restored_maybe_created",
            "Restored your unsaved issue. Its last Create may have gone through: check the tracker before "
            "creating it again.");
    } else {
        d.gridEditSuccess =
            SmatchetLocalization::T("newissue.draft_restored", "Restored your unsaved issue. Cancel discards it.");
    }
}

// At the open row's first frame: decides whether it is kept, and restores a kept entry into a row opened
// for typing. A create of the kept text still running keeps the entry as it is until it lands.
void DecideNewIssueRowDraftKeep(const AppController& app, UiDrawSession& d) {
    if (s_rowDraftKeep != RowDraftKeep::Undecided) {
        return;
    }
    // Also in a view without a description column, where the box never draws but its kept text is still sent.
    s_rowSiteKey = app.FocusedCacheBackendKey();
    s_rowPaneId = d.focusedPaneId;
    s_rowPaneShowsOtherSite = false;
    smatchet::ui::composer::LatchPane(s_rowComposer, s_rowSiteKey, app.FocusedBackendSupportsMentions());
    s_rowDraftScope = NewIssueRowDraftScope(app);
    if (!d.newIssueFocusSummaryPending) {
        s_rowDraftKeep = RowDraftKeep::NotKept;
        return;
    }
    s_rowDraftKeep = RowDraftKeep::Kept;
    s_rowDraftSyncedProject = d.newIssueDraft.ProjectKey;
    s_rowDraftSyncedTypeId = d.newIssueDraft.IssueTypeId;
    s_rowDraftSyncedTypeName = d.newIssueDraft.IssueTypeName;
    if (!d.newIssueCreateInFlight && s_rowDraftClosedInFlightScope != s_rowDraftScope) {
        RestoreNewIssueRowDraft(d);
    }
}

// A create finished: created or queued erases the entry it came from, one that may have gone through is
// marked, so the next restore says to check, and a definite refusal takes that mark back. Also when a
// view change closed the row meanwhile. Returns whether an entry stays.
bool SettleRowDraftCreate(const IssueCreateResult& r, bool rowClosedMeanwhile) {
    const std::string scope = rowClosedMeanwhile                     ? s_rowDraftClosedInFlightScope
                              : s_rowDraftKeep == RowDraftKeep::Kept ? s_rowDraftScope
                                                                     : std::string();
    s_rowDraftClosedInFlightScope.clear();
    const std::string nextIssue = rowClosedMeanwhile ? s_rowClosedNextIssue : std::string();
    const std::string changedText = rowClosedMeanwhile ? s_rowClosedText : std::string();
    s_rowClosedNextIssue.clear();
    s_rowClosedText.clear();
    if (r.Ok || r.QueuedOfflineId > 0) {
        EraseKeptRowDraft(scope);
        return !scope.empty() && !nextIssue.empty() &&
               smatchet::drafts::Put(kNewIssueRowDraftSurface, scope, nextIssue);
    }
    if (scope.empty()) {
        return false;
    }
    if (IsAmbiguousCreateFailure(r)) {
        smatchet::drafts::Put(kNewIssueRowMaybeCreatedSurface, scope, "1");
    } else if (!s_rowMarkedBeforeSend) {
        smatchet::drafts::Erase(kNewIssueRowMaybeCreatedSurface, scope);
    }
    if (!changedText.empty()) {
        (void)smatchet::drafts::Put(kNewIssueRowDraftSurface, scope, changedText); // as an open row keeps it
    }
    smatchet::drafts::DraftEntry kept;
    return smatchet::drafts::Get(kNewIssueRowDraftSurface, scope, kept);
}

// Cancel, "Discard draft" and Esc on an empty draft: close the row and drop everything typed.
void DiscardNewIssueDraft(UiDrawSession& d) {
    EraseOpenRowDraftAndReset();
    s_draftTextActiveId = 0;
    d.newIssueDraftActive = false;
    d.newIssueFocusSummaryPending = false;
    d.newIssueDraft = IssueDraft{};
    smatchet::newissue::ClearDraftEditBuffers(d.newIssueDraftEditBufs);
    d.newIssueMissingFieldIds.clear();
    d.newIssueQueueFallbackVisible = false;
    d.newIssueQueueFallbackError.clear();
    d.gridEditError.clear();
    d.gridEditSuccess.clear();
}

// Cancel, "Discard draft" and Esc: the staged copies of the row's files go too (DiscardStaged keeps a copy a queue
// row still names). Never called while the create runs: Cancel is disabled and Esc waits for it.
void DiscardNewIssueDraftAndFiles(AppController& app, UiDrawSession& d) {
    smatchet::ui::DiscardChips(app, s_rowChips, d.newIssueDraft.StagedAttachments);
    DiscardNewIssueDraft(d);
}

// Every typed text goes into the draft's field values, including the kept text of a field the view does not show.
void PrepareNewIssueDraftForSubmit(UiDrawSession& d) {
    for (const auto& kv : d.newIssueDraftEditBufs) {
        d.newIssueDraft.FieldValues[kv.first] = std::string(kv.second.c_str());
    }
    smatchet::newissue::ApplyUndrawnKeptTexts(d.newIssueDraft, s_rowDraftPending, d.newIssueDraftEditBufs);
    s_sentFields = d.newIssueDraft.FieldValues; // last: also the texts no column shows
}

// Empties a field for the next issue. False when it holds other text than the one sent: that stays.
bool ClearSentRowField(UiDrawSession& d, const std::string& fieldId, ImGuiID inputId) {
    const auto buf = d.newIssueDraftEditBufs.find(fieldId);
    if (buf != d.newIssueDraftEditBufs.end()) {
        const std::string live(buf->second.c_str());
        if (live != SentRowText(fieldId)) {
            d.newIssueDraft.FieldValues[fieldId] = live;
            return false;
        }
        SmatchetInput::DropFieldEdit(inputId); // ImGui's own copy would write the sent text back
        smatchet::newissue::EraseDraftEditBuffer(d.newIssueDraftEditBufs, buf);
    }
    d.newIssueDraft.FieldValues.erase(fieldId);
    return true;
}

// A row loaded from the offline queue is not kept, since the queue holds it. The next issue typed into it is held
// nowhere else, so it is kept, unless an unsaved issue of another row waits under the same entry.
void KeepNextIssueOfUnkeptRow() {
    smatchet::drafts::DraftEntry other;
    if (s_rowDraftKeep == RowDraftKeep::NotKept &&
        !smatchet::drafts::Get(kNewIssueRowDraftSurface, s_rowDraftScope, other)) {
        s_rowDraftKeep = RowDraftKeep::Kept;
    }
}

// "Create another": the issue was created or queued, and the row stays open for the next one. The project, the type and
// the other fields stay as they are; they count as the row's own text now, not as typed, so an untouched next issue is
// neither kept as a draft nor asked about on Esc.
void StartNextIssueInRow(UiDrawSession& d) {
    IssueDraft& draft = d.newIssueDraft;
    const bool summaryCleared = ClearSentRowField(d, "summary", s_summaryInputId);
    const bool descriptionCleared = ClearSentRowField(d, "description", s_rowComposer.inputId);
    if (descriptionCleared) {
        smatchet::ui::composer::ResetForNextText(s_rowComposer);
    }
    for (const auto& kv : d.newIssueDraftEditBufs) {
        if (kv.first != "summary" && kv.first != "description") {
            s_draftEditSeeds[kv.first] = SentRowText(kv.first); // typed while the create ran: typed text
            s_carriedOverFields.insert(kv.first);
        }
    }
    draft.ExistingIssueKey.clear();
    draft.ReplacesPending.reset(); // the next issue takes no queued one's place; the sent copy has its own hold
    draft.QueuedAccount.clear();   // that one's account; this issue goes to the account of its own submit
    draft.StagedAttachments.clear();
    smatchet::ui::ForgetChips(s_rowChips);
    s_rowDraftPending.clear();
    s_rowRetiredTexts.clear(); // carried over like the other fields, not typed for this issue
    KeepNextIssueOfUnkeptRow();
    s_rowDraftDirty = true;
    s_focusSummaryForNextIssue = summaryCleared && descriptionCleared;
}

// The issue is created or in the offline queue: says so, and closes the row or readies it for the next issue.
void FinishSentNewIssueDraft(UiDrawSession& d, const std::string& okMessage) {
    d.gridEditError.clear();
    d.gridEditSuccess = okMessage;
    d.newIssueMissingFieldIds.clear();
    d.newIssueQueueFallbackVisible = false;
    d.newIssueQueueFallbackError.clear();
    if (s_rowDraftKeep == RowDraftKeep::Kept) {
        EraseKeptRowDraft(s_rowDraftScope); // the tracker or the queue holds it now
    }
    if (d.cfg.CreateAnotherIssue && d.newIssueDraftActive) {
        StartNextIssueInRow(d);
        return;
    }
    ResetRowDraftKeep();
    smatchet::ui::ForgetChips(s_rowChips);
    d.newIssueDraftActive = false;
    d.newIssueDraft = IssueDraft{};
    smatchet::newissue::ClearDraftEditBuffers(d.newIssueDraftEditBufs);
}

// The draft as it is sent or queued: the Parent cell as the parent key, and mention tokens only for the site whose
// people were listed. The open row keeps its own values.
IssueDraft NewIssueDraftForSend(const AppController& app, const UiDrawSession& d) {
    IssueDraft out = d.newIssueDraft;
    smatchet::newissue::MapParentCell(out);
    const auto it = out.FieldValues.find("description");
    if (it != out.FieldValues.end()) {
        it->second =
            smatchet::ui::composer::TextForSend(s_rowComposer, it->second, app.FocusedCacheBackendKey(), d.cfg);
    }
    return out;
}

// False once another tracker site has the focus than the one the row was started on. Asked again right before a send,
// so the send itself never depends on the row having been closed first.
bool RowSiteHasFocus(const AppController& app, const UiDrawSession& d) {
    return smatchet::cache_keys::StartedKeyCoversKey(d.cfg, s_rowSiteKey, app.FocusedCacheBackendKey());
}

// Why a row of another tracker's issue is locked.
const char* RowOtherSiteText() {
    return SmatchetLocalization::Format("draft.other_site",
                                        "This issue is for %s. Go back to a grid of that tracker to create it.",
                                        smatchet::cache_keys::DescribeCacheBackendKey(s_rowSiteKey).c_str());
}

// The "Queue offline" button: the user chose to queue after a failed create. A worker saves the draft, and the row
// waits for it as for a create (PollNewIssueCreateResult).
void QueueNewIssueDraftOffline(AppController& app, UiDrawSession& d) {
    if (RowFilesPreparing()) {
        d.gridEditSuccess.clear();
        d.gridEditError = WaitPreparingText();
        return;
    }
    if (!RowSiteHasFocus(app, d)) {
        d.gridEditSuccess.clear();
        d.gridEditError = RowOtherSiteText();
        return;
    }
    PrepareNewIssueDraftForSubmit(d);
    IssueDraft failed = NewIssueDraftForSend(app, d);
    failed.QueuedAccount = d.newIssueQueueFallbackAccount; // not the account the settings name by now
    d.gridEditError.clear();
    MarkRowDraftSending(d);
    d.newIssueCreateFuture = smatchet::newissue::LaunchCreateOrFail(
        [&app, &d, &failed] { return smatchet::QueueCreateOfflineAsync(app, failed, d.newIssueSendKey); });
    d.newIssueCreateInFlight = true;
    s_rowSavingToQueue = true;
}

// Shown over another pane's grid than the row's: the error says whose issue this is.
void NameRowSiteInError(UiDrawSession& d) {
    if (d.focusedPaneId != s_rowPaneId && !s_rowSiteKey.empty()) {
        d.gridEditError.insert(0, smatchet::cache_keys::DescribeCacheBackendKey(s_rowSiteKey) + ": ");
    }
}

// Nothing was queued: says why and offers the button again. The row keeps its text and the hold on its files.
void TellRowNotQueued(UiDrawSession& d, const std::string& why) {
    d.gridEditSuccess.clear();
    d.gridEditError = SmatchetLocalization::Format(
        "newissue.queue_failed", "The issue could not be saved to the offline queue: %s", why.c_str());
    NameRowSiteInError(d);
    d.newIssueQueueFallbackVisible = true;
    d.newIssueQueueFallbackError = why;
}

/** Shared submit path used by both the Create button and the Enter-on-Summary shortcut.
 *  Mirrors the legacy inline body so behaviour stays identical regardless of which
 *  surface triggers the create. Caller is responsible for gating on `!disabled` and
 *  `!projectMissing` — the helper itself does no precondition checks. */
void TrySubmitNewIssueDraft(AppController& app, UiDrawSession& d) {
    if (RowFilesPreparing()) {
        d.gridEditSuccess.clear();
        d.gridEditError = WaitPreparingText();
        return;
    }
    if (!RowSiteHasFocus(app, d)) {
        d.gridEditSuccess.clear();
        d.gridEditError = RowOtherSiteText();
        return;
    }
    PrepareNewIssueDraftForSubmit(d);
    const IssueDraft toSend = NewIssueDraftForSend(app, d);
    d.gridEditError.clear();
    d.newIssueQueueFallbackVisible = false;
    d.newIssueQueueFallbackError.clear();
    d.newIssueMissingFieldIds = IssueDraftHelpers::MissingRequiredFields(
        toSend, app.GetRequiredFieldSet(toSend.ProjectKey, toSend.IssueTypeId, toSend.IssueTypeName));
    if (!d.newIssueMissingFieldIds.empty()) {
        d.gridEditSuccess.clear();
        std::vector<std::string> names =
            IssueDraftHelpers::MapFieldIdsToNames(d.newIssueMissingFieldIds, *app.GetAvailableFields());
        d.gridEditError = std::string(kMissingRequiredBanner) + JoinStrings(names, ", ");
    } else {
        // Unreachable tracker: the create worker saves the draft to the offline queue (Quality Pillar 6).
        MarkRowDraftSending(d);
        d.newIssueSendKey = app.FocusedCacheBackendKey();
        d.newIssueCreateFuture = smatchet::newissue::LaunchCreateOrFail([&app, &toSend] {
            std::future<IssueCreateResult> create = app.CreateOrQueueIssueAsync(toSend);
            // The create has its own lease by now, and hands it back if it fails; two would keep the copies of a create
            // that then succeeds. A launch that throws has none, so the row keeps this one.
            s_rowChips.Hold.reset();
            return create;
        });
        d.newIssueCreateInFlight = true;
        s_rowSavingToQueue = false;
    }
}

// A field the last Create flagged as missing now holds a value: drop its red mark and
// "(required)" line, and shrink the "Missing required fields" banner to the fields still empty
// (or clear it). The banner a tracker refusal raised is left alone: only the next Create can
// say whether the tracker accepts the draft now.
void ClearMissingMark(const AppController& app, UiDrawSession& d, const std::string& fieldId) {
    std::vector<std::string>& missing = d.newIssueMissingFieldIds;
    const auto before = missing.size();
    missing.erase(std::remove_if(missing.begin(), missing.end(),
                                 [&fieldId](const std::string& id) {
                                     return id == fieldId || (fieldId == "parent" && id == "__parent__");
                                 }),
                  missing.end());
    if (missing.size() == before ||
        d.gridEditError.compare(0, kMissingRequiredBannerLen, kMissingRequiredBanner) != 0) {
        return;
    }
    if (missing.empty()) {
        d.gridEditError.clear();
        return;
    }
    const std::vector<std::string> names = IssueDraftHelpers::MapFieldIdsToNames(missing, *app.GetAvailableFields());
    d.gridEditError = std::string(kMissingRequiredBanner) + JoinStrings(names, ", ");
}

// The text a field's input edits, made on its first draw from the kept text waiting for it, else from `seed`. It grows
// with the text (#3259); only the description's composer needs a fixed size, NUL-padded, which `fixedSize` gives.
std::string& EnsureDraftEditBuf(UiDrawSession& d, const std::string& fieldId, const std::string& seed,
                                size_t fixedSize = 0) {
    const auto made = d.newIssueDraftEditBufs.emplace(fieldId, std::string());
    std::string& buf = made.first->second;
    if (made.second) {
        s_draftEditSeeds[fieldId] = seed;
        buf = seed;
        const auto pending = s_rowDraftPending.find(fieldId);
        if (pending != s_rowDraftPending.end()) {
            buf = pending->second;
            d.newIssueDraft.FieldValues[fieldId] = buf;
            s_rowDraftPending.erase(pending);
        }
        const auto retired = s_rowRetiredTexts.find(fieldId);
        if (retired != s_rowRetiredTexts.end()) {
            if (retired->second == buf) {
                s_draftEditSeeds[fieldId].clear(); // typed before the field was a dropdown: still not an opening text
            }
            s_rowRetiredTexts.erase(retired);
        }
        if (fixedSize > 0) {
            buf.resize((std::max)(fixedSize, buf.size() + 64), '\0');
        }
    }
    return buf;
}

// The issue exists but a field or a file did not reach it: one message with the key and the first failure. The
// error banner replaces the success banner, so the key goes in it too. PartialFailureSummary also says how many
// wait in the offline queue.
void ReportCreatedWithFailures(UiDrawSession& d, const IssueCreateResult& r) {
    if (!r.Ok || !HasPartialFailure(r)) {
        return;
    }
    d.gridEditSuccess.clear();
    d.gridEditError = "Created " + r.IssueKey + ", but " + PartialFailureSummary(r);
}

// The row a view change closed while its create ran: a toast tells how the create ended (#3258).
void ToastClosedRowResult(const IssueCreateResult& r, bool textKept) {
    std::string text;
    ToastType type = ToastType::Error;
    if (r.Ok) {
        type = HasPartialFailure(r) ? ToastType::Warning : ToastType::Success;
        text = "Created " + r.IssueKey + (HasPartialFailure(r) ? ", but " + PartialFailureSummary(r) : ".");
    } else if (r.QueuedOfflineId > 0) {
        const char* const waits = smatchet::ui::WaitsForSettingsText(r.HeldForAccount, r.HeldForSite);
        type = waits != nullptr ? ToastType::Warning : ToastType::Info;
        text = waits != nullptr
                   ? waits
                   : SmatchetLocalization::T("quickcreate.queued_offline", "Offline detected; queued for replay.");
    } else {
        text = SmatchetLocalization::Format("newissue.create_failed", "The issue was not created: %s", r.Error.c_str());
        if (IsAmbiguousCreateFailure(r)) {
            text = r.Error + " " + kAmbiguousCreateHint;
        }
    }
    if (textKept) {
        text += std::string(" ") + SmatchetLocalization::T("newissue.text_kept", "+ New Issue brings your text back.");
    }
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.new_issue", "New issue"), text, type);
}

// Inactive-row "+ New issue" cell: seeds a fresh draft from the last visible ticket.
void DrawNewIssueInactiveCell(AppController& app, UiDrawSession& d, const TrackerConfig& cfg,
                              const CachedTicket* lastVisibleTicket) {
    ImGui::TableSetColumnIndex(0);
    if (ImGui::SmallButton("+ New Issue")) { // P2-L5: match the header button label
        if (TellNewIssueRowIsBusy(app, d)) {
            return; // the row open in another pane, or being created, keeps its text
        }
        if (lastVisibleTicket) {
            const std::vector<std::string>& inheritIds = smatchet::tracker::NewIssueInheritFieldIdsFor(cfg);
            // No global cfg.ProjectKey exists — pass "" as the legacy fallback.
            const ITrackerBackend* b = app.GetTrackerBackend();
            const std::string resolvedProject = smatchet::ResolveProjectForDraft(
                b ? &b->Connectivity() : nullptr, cfg.JqlQuery, lastVisibleTicket->id, std::string());
            d.newIssueDraft =
                IssueDraftHelpers::FromCachedTicket(*lastVisibleTicket, *app.GetAvailableFields(), resolvedProject,
                                                    cfg.DefaultIssueTypeId, cfg.DefaultIssueTypeName, inheritIds);
        } else {
            d.newIssueDraft = app.BuildDraftFromLastTicket(cfg);
        }
        if (!d.newIssueDraft.ParentKey.empty()) {
            d.newIssueDraft.FieldValues["parent"] = d.newIssueDraft.ParentKey;
        }
        d.newIssueDraftActive = true;
        d.newIssueScrollDraftRowIntoViewPending = true;
        d.newIssueFocusSummaryPending = true;
        smatchet::newissue::ClearDraftEditBuffers(d.newIssueDraftEditBufs);
        d.newIssueMissingFieldIds.clear();
        d.newIssueQueueFallbackVisible = false;
        d.newIssueQueueFallbackError.clear();
        d.gridEditError.clear();
        d.gridEditSuccess.clear();
        // Seed the project-change guard with the draft's initial project so the first
        // render doesn't redundantly refetch a catalog AppController already loaded at startup.
        d.newIssueDraftLastFetchedProjectKey = d.newIssueDraft.ProjectKey;
    }
}

ImRect s_lastDropZone;
bool s_lastDropZoneSet = false;

// The draft row's drop zone: the table's width by the whole row's height (the description box is taller than the ID
// cell), clipped to what the table shows, so a row scrolled under the header takes no drop aimed elsewhere. Call after
// the row's last cell, while the row is still open: the table has not yet folded that cell into RowPosY2, so the
// window's furthest cursor gives the bottom.
void HandleDraftRowDrop(AppController& app, const UiDrawSession& d) {
    const ImGuiTable* table = ImGui::GetCurrentTable();
    const ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    if (table == nullptr || window == nullptr) {
        return;
    }
    const float bottom = std::max(table->RowPosY2, window->DC.CursorMaxPos.y + table->RowCellPaddingY);
    ImRect zone(table->OuterRect.Min.x, table->RowPosY1, table->OuterRect.Max.x, bottom);
    zone.ClipWithFull(table->BgClipRect); // below the frozen header row once rows scroll under it
    s_lastDropZone = zone;
    s_lastDropZoneSet = true;
    if (zone.IsInverted()) {
        return;
    }
    std::vector<std::string> dropped;
    if (!smatchet::ui::FileDropZone("new issue row", zone.Min.x, zone.Min.y, zone.Max.x, zone.Max.y, dropped)) {
        return;
    }
    if (!app.FocusedBackendSupportsAttachments()) {
        smatchet::ui::ToastAttachmentsUnsupported();
        return;
    }
    if (d.newIssueCreateInFlight) {
        smatchet::ui::ToastAttachmentsWaitForSend();
        return;
    }
    smatchet::ui::StageChipFiles(app, s_rowChips, dropped, smatchet::staging::StageOrigin::Drop);
}

void RunDraftAttachmentPicker(AppController& app, UiDrawSession& d) {
    app.RequestOpenFilePaths(true, d.cfg.LastImportDirectory, [&app](const std::vector<std::string>& paths) {
        smatchet::ui::StageChipFiles(app, s_rowChips, paths, smatchet::staging::StageOrigin::Picker);
    });
}

// "Add attachment..." and "Clear all": only on a tracker that takes attachments. Drawn inside the cell's in-flight
// disabled block.
void DrawDraftAttachmentButtons(AppController& app, UiDrawSession& d, const ImVec2& buttonSize) {
    // The phone's key column is too narrow for the full label.
    const bool phone = d.effectiveUiMode == EffectiveUiMode::Mobile;
    if (ImGui::Button(phone ? SmatchetLocalization::T("mobile.new_issue.attach", "Attach...") : "Add attachment...",
                      buttonSize)) {
        RunDraftAttachmentPicker(app, d);
    }
    if (!d.newIssueDraft.StagedAttachments.empty() || RowFilesPreparing()) {
        if (ImGui::Button("Clear all##clratt", buttonSize)) {
            smatchet::ui::DiscardChips(app, s_rowChips, d.newIssueDraft.StagedAttachments);
        }
    }
}

// The Cancel / Esc question once anything is typed or attached.
void DrawDraftDiscardConfirm(AppController& app, UiDrawSession& d) {
    if (s_openDiscardConfirmPending) {
        s_openDiscardConfirmPending = false;
        ImGui::OpenPopup("Discard draft?##newissue_cancel_confirm");
    }
    const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::DiscardQuestion(
        s_discardQuestion, "Discard draft?##newissue_cancel_confirm",
        SmatchetLocalization::T("draft.cancel_confirm", "Discard this draft? Typed fields and staged "
                                                        "attachments will be lost."),
        "Discard draft", "Keep editing");
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        DiscardNewIssueDraftAndFiles(app, d);
    }
}

// Brings the opened row into view, anchored on its tall first cell, whose group is the last item. A table body lower
// than that cell (a short window with a panel docked under the grid) keeps the top of the row, and Create in any case.
void ScrollDraftCellIntoView(float createBottomY) {
    const ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    const float bodyHeight = window->InnerRect.GetHeight() - window->DecoInnerSizeY1; // under the frozen header
    const float top = ImGui::GetItemRectMin().y;
    const float bottom = ImGui::GetItemRectMax().y;
    if (bottom - top <= bodyHeight) {
        ImGui::SetScrollHereY(1.0f);
        return;
    }
    ImGui::SetScrollFromPosY(std::max(top + bodyHeight, createBottomY) - window->Pos.y, 1.0f);
}

void DrawDraftIdColumnCell(AppController& app, UiDrawSession& d) {
    ImGui::PushID("newissue_draft_id");
    ImGui::BeginGroup();
    ImGui::TextDisabled("[new]");

    const bool disabled = d.newIssueCreateInFlight;
    const bool attachmentsOn = app.FocusedBackendSupportsAttachments();

    const ImVec2 draftActionBtn(ImGui::GetContentRegionAvail().x, 0.0f);
    if (disabled)
        ImGui::BeginDisabled();
    // Submit requires an explicit project pick and every file prepared. Disable + tooltip otherwise.
    const bool projectMissing = d.newIssueDraft.ProjectKey.empty();
    const bool preparing = RowFilesPreparing();
    const bool locked = !RowSiteHasFocus(app, d);
    const bool createBlocked = projectMissing || preparing || locked;
    if (createBlocked) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Create", draftActionBtn)) {
        TrySubmitNewIssueDraft(app, d);
    }
    const float createBottomY = ImGui::GetItemRectMax().y;
    if (createBlocked) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", locked           ? RowOtherSiteText()
                                    : projectMissing ? SmatchetLocalization::T("draft.project.submit_disabled_tooltip",
                                                                               "Pick a project")
                                                     : WaitPreparingText());
        }
    } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s", smatchet::ui::KeyNamedText(
                      SmatchetLocalization::T("draft.create_tooltip", "Create the issue (Ctrl+Enter in any field)"))
                      .c_str());
    }
    DrawCreateAnotherCheckbox(d);
    const bool canOfferFallbackQueue = !disabled && d.newIssueQueueFallbackVisible;
    if (canOfferFallbackQueue) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.82f, 0.35f, 1.0f));
        ImGui::TextUnformatted("Create failed. Queue instead?");
        ImGui::PopStyleColor();
        ImGui::BeginDisabled(preparing);
        if (ImGui::Button("Queue offline", draftActionBtn)) {
            QueueNewIssueDraftOffline(app, d);
        }
        ImGui::EndDisabled();
    }
    // P2-H4: Cancel is instant only while the draft is still empty seed data. Once the
    // user has typed a summary/description or staged attachments, the click routes
    // through a Discard/Keep confirm — up to 64 KB of writing should not die to one
    // stray click next to Create.
    if (ImGui::Button("Cancel", draftActionBtn)) {
        if (DraftHasTypedText(d) || !d.newIssueDraft.StagedAttachments.empty() || preparing) {
            ImGui::OpenPopup("Discard draft?##newissue_cancel_confirm");
        } else {
            DiscardNewIssueDraftAndFiles(app, d);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s",
                          smatchet::ui::KeyNamedText(
                              SmatchetLocalization::T("draft.cancel_tooltip", "Discard the draft (Esc in any field)"))
                              .c_str());
    }
    DrawDraftDiscardConfirm(app, d);
    if (attachmentsOn) {
        DrawDraftAttachmentButtons(app, d, draftActionBtn);
    }
    if (disabled)
        ImGui::EndDisabled();

    smatchet::ui::DrawChipStrip("##newissueattstrip", app, s_rowChips, d.newIssueDraft.StagedAttachments, disabled);

    ImGui::EndGroup();
    if (d.newIssueScrollDraftRowIntoViewPending) {
        ScrollDraftCellIntoView(createBottomY);
        d.newIssueScrollDraftRowIntoViewPending = false;
    }
    if (attachmentsOn && ImGui::BeginPopupContextItem("newissue_draft_att_ctx")) {
        if (ImGui::MenuItem("Add attachment...") && !d.newIssueCreateInFlight) {
            RunDraftAttachmentPicker(app, d);
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

// The type dropdown reads its selection from the field value, so it follows the draft's own id and name.
void ShowDraftType(IssueDraft& draft) {
    draft.FieldValues["issuetype"] = draft.IssueTypeId.empty() ? draft.IssueTypeName : draft.IssueTypeId;
}

// Under a field that takes no more text: a paste was cut, or the next one will be.
void DrawFieldFullNotice(const std::string& buf) {
    if (smatchet::newissue::FieldIsFull(buf)) {
        ImGui::TextColored(SmatchetTheme::GetActiveSemanticColors().WarningText, "%s",
                           SmatchetLocalization::T("draft.field_full", "This field is full. Longer text was cut."));
    }
}

// The field drew as a text input before its options were known, and is a dropdown now: what was typed becomes its value
// and the input goes, or its old text would replace the next pick at Create (#3253).
void RetireDraftTextInput(UiDrawSession& d, const std::string& fieldId) {
    const auto buf = d.newIssueDraftEditBufs.find(fieldId);
    if (buf != d.newIssueDraftEditBufs.end()) {
        const std::string live = buf->second.empty() ? std::string() : std::string(buf->second.data());
        const auto seed = s_draftEditSeeds.find(fieldId);
        if (seed == s_draftEditSeeds.end() || seed->second != live) {
            d.newIssueDraft.FieldValues[fieldId] = live;
            s_rowRetiredTexts[fieldId] = live;
        }
        smatchet::newissue::EraseDraftEditBuffer(d.newIssueDraftEditBufs, buf);
    }
    const auto pending = s_rowDraftPending.find(fieldId);
    if (pending != s_rowDraftPending.end()) {
        d.newIssueDraft.FieldValues[fieldId] = pending->second;
        s_rowRetiredTexts[fieldId] = pending->second;
        s_rowDraftPending.erase(pending);
    }
    s_draftEditSeeds.erase(fieldId);
}

// Once the catalog on screen is the draft project's: the type carried over by name gets its id there.
void ResolveRowType(const AppController& app, UiDrawSession& d, const std::vector<TrackerField>& catalog,
                    const std::string& catalogProject) {
    if (s_rowTypeCarried && RowSiteHasFocus(app, d) && catalogProject == d.newIssueDraft.ProjectKey) {
        s_rowTypeCarried = false;
        smatchet::newissue::ResolveCarriedType(d.newIssueDraft, catalog);
        ShowDraftType(d.newIssueDraft);
    }
}

// Free-text draft input: multiline Markdown editor for the description, otherwise a single-line
// input. The summary input additionally auto-focuses on open and submits the draft on Enter.
void DrawDraftTextFieldInput(AppController& app, UiDrawSession& d, const std::string& fieldId,
                             const std::string& current) {
    if (fieldId == "description") {
        // Description uses a multiline editor so users can write rich content using
        // Markdown. The create-payload layer (TrackerFieldPayload / PlaneClient) converts
        // Markdown → ADF or → HTML on submit. Buffer sized to match the grid modal.
        namespace composer = smatchet::ui::composer;
        constexpr size_t kDescBuf = 64 * 1024;
        std::string& buf = EnsureDraftEditBuf(d, fieldId, current, kDescBuf);
        const float descHeight = ImGui::GetTextLineHeightWithSpacing() * 7.0f;
        const auto onEdited = [&] {
            d.newIssueQueueFallbackVisible = false;
            d.newIssueQueueFallbackError.clear();
            d.newIssueDraft.FieldValues[fieldId] = std::string(buf.c_str());
            s_rowDraftDirty = true;
            if (!TrimCopy(std::string(buf.c_str())).empty()) {
                ClearMissingMark(app, d, fieldId);
            }
        };
        composer::ComposerOptions opts;
        opts.templates = true;
        opts.preview = true;
        opts.mentions = true;
        // The bar (Template picker, Preview toggle, Markdown hint) sits above the box.
        if (composer::DrawBar(s_rowComposer, opts, d.cfg.DescriptionTemplates, &buf[0], buf.size(),
                              d.newIssueDraft.ProjectKey)) {
            onEdited();
        }
        if (composer::PreviewActive(s_rowComposer)) {
            composer::DrawPreview(s_rowComposer, buf.c_str(), ImVec2(-FLT_MIN, descHeight));
            return;
        }
        if (composer::ConsumeFocusInput(s_rowComposer)) {
            ImGui::SetKeyboardFocusHere();
        }
        // No AllowTabInput: Tab moves to the next field like every other input in the row.
        if (ImGui::InputTextMultiline("##input", &buf[0], buf.size(), ImVec2(-FLT_MIN, descHeight),
                                      ImGuiInputTextFlags_CallbackAlways, composer::InputCallback(),
                                      composer::CallbackUserData(s_rowComposer))) {
            onEdited();
        }
        composer::NoteInput(s_rowComposer);
        if (ImGui::IsItemActive()) {
            s_draftTextActiveId = ImGui::GetItemID();
        }
        DrawFieldFullNotice(buf);
        composer::DrawMentionPopup(app, s_rowComposer, opts);
        return;
    }

    std::string& buf = EnsureDraftEditBuf(d, fieldId, current);
    // Summary gets two affordances of the "+ New Issue" flow: the caret when the row opens (or stays open for the next
    // issue), and Enter submits the draft under the same gates as the Create button.
    const bool isSummary = (fieldId == "summary");
    if (isSummary && d.newIssueFocusSummaryPending) {
        ImGui::SetKeyboardFocusHere();
        d.newIssueFocusSummaryPending = false;
    }
    const SmatchetInput::TextResult typed = SmatchetInput::Text("##input", buf);
    const ImGuiID inputId = ImGui::GetItemID();
    if (typed.active) {
        s_draftTextActiveId = inputId;
    }
    if (isSummary) {
        s_summaryInputId = inputId;
    }
    if (typed.edited) {
        s_rowDraftDirty = true;
        // The summary reaches FieldValues only on Enter or Create, so the mark is cleared from the text here.
        if (!TrimCopy(buf).empty()) {
            ClearMissingMark(app, d, fieldId);
        }
    }
    if (!(isSummary ? typed.enterCommitted : typed.edited)) {
        return;
    }
    d.newIssueQueueFallbackVisible = false;
    d.newIssueQueueFallbackError.clear();
    d.newIssueDraft.FieldValues[fieldId] = buf;
    if (!isSummary || d.newIssueCreateInFlight) {
        return;
    }
    if (d.newIssueDraft.ProjectKey.empty()) {
        // Enter cannot create without a project: say so, the way Ctrl+Enter does.
        d.gridEditSuccess.clear();
        d.gridEditError = SmatchetLocalization::T("draft.project.submit_disabled_tooltip", "Pick a project");
    } else if (!TrimCopy(buf).empty()) {
        TrySubmitNewIssueDraft(app, d);
    }
}

// The labels cell. Its value lives in the row's edit buffers like a typed field's, so the kept draft holds it and Esc
// asks before it is lost.
void DrawDraftLabelsCell(const AppController& app, UiDrawSession& d, const TrackerField* field,
                         const std::string& fieldId, const std::string& current) {
    std::string& buf = EnsureDraftEditBuf(d, fieldId, current);
    if (!DrawDraftLabelsCombo(app, d, field, fieldId, buf)) {
        return;
    }
    d.newIssueDraft.FieldValues[fieldId] = buf;
    d.newIssueQueueFallbackVisible = false;
    d.newIssueQueueFallbackError.clear();
    s_rowDraftDirty = true;
    if (!buf.empty()) {
        ClearMissingMark(app, d, fieldId);
    }
}

// A field of a row for another tracker, as plain text. No input is drawn: this tracker's field list would decide its
// kind, and its pickers list other projects and people. A value that is no typed text may be an id of the row's own
// tracker, so it is not shown.
void DrawLockedDraftCell(const UiDrawSession& d, const std::string& fieldId) {
    std::string text;
    const auto typed = d.newIssueDraftEditBufs.find(fieldId);
    const auto pending = s_rowDraftPending.find(fieldId); // restored, and no input drew since
    const auto value = d.newIssueDraft.FieldValues.find(fieldId);
    if (fieldId == "project") {
        text = d.newIssueDraft.ProjectKey;
    } else if (fieldId == "issuetype") {
        text = d.newIssueDraft.IssueTypeName;
    } else if (typed != d.newIssueDraftEditBufs.end() && !typed->second.empty()) {
        text = typed->second.data();
    } else if (pending != s_rowDraftPending.end()) {
        text = pending->second;
    } else if ((fieldId == "summary" || fieldId == "description") && value != d.newIssueDraft.FieldValues.end()) {
        text = value->second;
    }
    const std::size_t line = text.find('\n');
    if (line != std::string::npos) {
        text.replace(line, std::string::npos, "..."); // a long description must not push the grid off the window
    }
    ImGui::TextDisabled("%s", text.empty() ? "-" : text.c_str());
}

// One non-Id column cell of the active draft row: required/missing affordances, the project
// picker, catalog-option dropdown, multiline description, or plain text input. Owns its
// PushID/PopID and the per-cell FrameBg PushStyleColor/PopStyleColor pairing.
void DrawDraftFieldColumnCell(AppController& app, UiDrawSession& d, const std::vector<TrackerField>& catalog,
                              const TrackerConfig& cfg, const TicketGridColumn& column,
                              const std::unordered_set<std::string>& missing,
                              const std::unordered_set<std::string>& requiredIds) {
    const std::string& fieldId = column.FieldId;
    if (fieldId == "id" || (IssueDraftHelpers::IsCreateSuppressedFieldId(fieldId) && fieldId != "status")) {
        ImGui::TextDisabled("-");
        return;
    }

    auto catIt = std::find_if(catalog.begin(), catalog.end(), [&](const auto& f) { return f.Id == fieldId; });
    const TrackerField* field = (catIt != catalog.end()) ? &(*catIt) : nullptr;

    const bool isMissing = missing.count(fieldId) > 0 || (fieldId == "summary" && missing.count("summary") > 0) ||
                           (fieldId == "parent" && missing.count("__parent__") > 0);
    // Required-ness fans in from two sources: the field catalog's per-field IsRequired (set
    // by Plane's `is_required`) and the active issue type's per-project RequiredFieldIds
    // (Jira's create-meta). Either marks the field with the red-asterisk affordance.
    const bool isRequired = (field && field->IsRequired) || requiredIds.count(fieldId) > 0;
    if (isMissing) {
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.55f, 0.15f, 0.15f, 0.45f));
    }

    ImGui::PushID(fieldId.c_str());

    if (isRequired) {
        smatchet::ui::DrawRequiredMark();
        ImGui::SameLine(0.0f, 4.0f);
    }

    ImGui::SetNextItemWidth(-FLT_MIN);

    const std::string& current = d.newIssueDraft.FieldValues[fieldId];

    // Project gets the dedicated picker (recent picks + the tracker's projects + cached ones).
    if (fieldId == "project") {
        std::string sel = d.newIssueDraft.ProjectKey;
        if (SmatchetProjectPicker::Draw("draft_project", d.newIssueProjectPickerState, app, cfg, sel)) {
            if (sel != d.newIssueDraft.ProjectKey && !d.newIssueDraft.IssueTypeName.empty()) {
                smatchet::newissue::CarryTypeByName(d.newIssueDraft);
                ShowDraftType(d.newIssueDraft);
            }
            s_rowTypeCarried = s_rowTypeCarried || sel != d.newIssueDraft.ProjectKey;
            d.newIssueDraft.ProjectKey = sel;
            d.newIssueDraft.FieldValues[fieldId] = sel;
            d.newIssueQueueFallbackVisible = false;
            d.newIssueQueueFallbackError.clear();
            if (!sel.empty()) {
                ClearMissingMark(app, d, fieldId);
            }
        }
        ImGui::PopID();
        if (isMissing) {
            ImGui::PopStyleColor();
        }
        return;
    }

    // IssueType / other catalog-option dropdowns come from catalog option sets when available.
    if (SmatchetNewIssueDraft::detail::FieldUsesOptionDropdown(fieldId, field)) {
        RetireDraftTextInput(d, fieldId);
        if (DrawDraftOptionCombo(app, d, field, fieldId, current)) {
            s_rowDraftDirty = true; // the pick can replace a text that was typed there
            if (fieldId == "issuetype") {
                if (s_rowTypeCarried) {
                    // From another project's list the id would be that project's: the name waits for this one's.
                    d.newIssueDraft.IssueTypeId.clear();
                }
                ShowDraftType(d.newIssueDraft);
            }
            ClearMissingMark(app, d, fieldId);
        }
    } else if (TrackerLabelsEditor::IsLabelsField(fieldId)) {
        DrawDraftLabelsCell(app, d, field, fieldId, current);
    } else {
        DrawDraftTextFieldInput(app, d, fieldId, current);
    }

    // Validation hint: a required field that failed the last Create attempt earns an inline
    // "(required)" line right under its input. The red FrameBg already flags the cell; this
    // adds a textual cue so the cause is obvious without having to read the banner.
    if (isRequired && isMissing) {
        ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().ErrorText);
        ImGui::TextUnformatted(SmatchetLocalization::T("field.required_inline_hint", "(required)"));
        ImGui::PopStyleColor();
    }

    ImGui::PopID();

    if (isMissing) {
        ImGui::PopStyleColor();
    }
}

// Draft-wide keys, read before any field draws so the field keeps its text: an InputText that is
// still active when a key reaches it acts on it itself.
//   Ctrl+Enter (or Ctrl+keypad Enter) in a draft text field submits through the Create path.
//   Esc in a draft text field discards an empty draft and asks first when anything is typed.
// ImGui's keyboard-nav cancel runs in NewFrame and has already taken the caret out of the field
// on an Esc frame (keeping its text), so Esc also counts when the field held the caret last frame.
void HandleDraftRowKeys(AppController& app, UiDrawSession& d) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    // First: the composer reads its keys (Ctrl+P, the people popup's) before the row's own.
    smatchet::ui::composer::BeginFrame(s_rowComposer);
    // The description preview counts as the field: Esc and Ctrl+Enter keep their meaning there.
    const bool previewFocused = s_rowComposer.previewOn && s_rowComposer.previewFocused;
    if (s_draftTextActiveId == 0 && !previewFocused) {
        return;
    }
    const bool activeNow = (s_draftTextActiveId != 0 && g.ActiveId == s_draftTextActiveId) || previewFocused;
    const bool activeLastFrame = s_draftTextActiveId != 0 && g.ActiveIdPreviousFrame == s_draftTextActiveId;
    const bool submit = activeNow && (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Enter) ||
                                      ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_KeypadEnter));
    const bool escape = !submit && (activeNow || activeLastFrame) &&
                        !smatchet::ui::composer::PopupOwnsKey(s_rowComposer, ImGuiKey_Escape) &&
                        ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (!submit && !escape) {
        return;
    }
    if (escape && d.newIssueCreateInFlight) {
        return; // Cancel is disabled while the create runs; Esc waits for it too.
    }
    if (activeNow && g.ActiveId != 0 && g.ActiveId == s_draftTextActiveId) {
        ImGui::ClearActiveID();
    }
    if (submit) {
        g.NavActivateId = 0;
        g.NavActivateDownId = 0;
        g.NavActivatePressedId = 0;
        if (d.newIssueCreateInFlight) {
            return;
        }
        if (d.newIssueDraft.ProjectKey.empty()) {
            d.gridEditSuccess.clear();
            d.gridEditError = SmatchetLocalization::T("draft.project.submit_disabled_tooltip", "Pick a project");
            return;
        }
        TrySubmitNewIssueDraft(app, d); // waits while a file is preparing
        return;
    }
    if (DraftHasTypedText(d) || !d.newIssueDraft.StagedAttachments.empty() || RowFilesPreparing()) {
        s_openDiscardConfirmPending = true;
        return;
    }
    DiscardNewIssueDraftAndFiles(app, d);
}

// Ctrl+V or Shift+Insert in a draft text field with copied files or an image on the clipboard: they become chips.
// Text on the clipboard wins (DecidePasteRoute), so a text paste is never turned into a file; ImGui pastes it.
void HandleDraftRowPaste(AppController& app, const UiDrawSession& d) {
    if (s_draftTextActiveId == 0 || GImGui->ActiveId != s_draftTextActiveId) {
        return;
    }
    if (!ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V) &&
        !ImGui::IsKeyChordPressed(ImGuiMod_Shift | ImGuiKey_Insert)) {
        return;
    }
    const smatchet::PasteRoute route = smatchet::DecidePasteRoute(app.ProbeClipboard());
    if (route != smatchet::PasteRoute::Files && route != smatchet::PasteRoute::Image) {
        return;
    }
    if (!app.FocusedBackendSupportsAttachments()) {
        smatchet::ui::ToastAttachmentsUnsupported();
        return;
    }
    if (d.newIssueCreateInFlight) {
        smatchet::ui::ToastAttachmentsWaitForSend();
        return;
    }
    smatchet::ui::StageChipClipboard(app, s_rowChips);
}

// Moves a kept entry with its "may have been created" mark. Stored under the new scope before the old one goes: false,
// and nothing moved, when the store refuses it.
bool MoveKeptRowDraft(const std::string& from, const std::string& to) {
    smatchet::drafts::DraftEntry kept;
    const bool stored = smatchet::drafts::Get(kNewIssueRowDraftSurface, from, kept);
    smatchet::drafts::DraftEntry mark;
    const bool marked = smatchet::drafts::Get(kNewIssueRowMaybeCreatedSurface, from, mark);
    if ((marked && !smatchet::drafts::Put(kNewIssueRowMaybeCreatedSurface, to, mark.Text)) ||
        (stored && !smatchet::drafts::Put(kNewIssueRowDraftSurface, to, kept.Text))) {
        smatchet::drafts::Erase(kNewIssueRowMaybeCreatedSurface, to);
        return false;
    }
    EraseKeptRowDraft(from); // and the open row writes its own text under the new scope at the next sync
    return true;
}

// The row was opened before a tracker was set up, or before Linear named the user: the site focused since is its own,
// and its kept entry moves there, unless that site already has a kept draft.
void AdoptFirstRowSite(const AppController& app) {
    s_rowSiteKey = app.FocusedCacheBackendKey();
    smatchet::ui::composer::RelatchPane(s_rowComposer, s_rowSiteKey, app.FocusedBackendSupportsMentions());
    const std::string scope = NewIssueRowDraftScope(app);
    smatchet::drafts::DraftEntry other;
    if (s_rowDraftKeep == RowDraftKeep::Kept && !smatchet::drafts::Get(kNewIssueRowDraftSurface, scope, other) &&
        MoveKeptRowDraft(s_rowDraftScope, scope)) {
        s_rowDraftScope = scope;
    }
}

} // namespace

// Poll the async create future (if ready) and fold its result into the draft/banner state.
void PollNewIssueCreateResult(UiDrawSession& d) {
    if (d.newIssueCreateInFlight && d.newIssueCreateFuture.valid() &&
        d.newIssueCreateFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        d.newIssueCreateInFlight = false; // before the result is taken, so nothing can leave the row waiting
        const bool savingToQueue = s_rowSavingToQueue;
        s_rowSavingToQueue = false;
        IssueCreateResult r = // not const: the lease is moved out below
            smatchet::ui::GetFutureOr(d.newIssueCreateFuture, smatchet::ui::CreateResultForFailedTask);
        // Created or queued, also when a view change closed the row meanwhile: the kept entry must not come
        // back on the next "+ New Issue", or the issue would be filed twice.
        const bool textKept = SettleRowDraftCreate(r, d.newIssueDiscardAsyncCreateResult);
        if (d.newIssueDiscardAsyncCreateResult) {
            d.newIssueDiscardAsyncCreateResult = false;
            ReportCreatedWithFailures(d, r);
            ToastClosedRowResult(r, textKept);
        } else if (r.Ok) {
            FinishSentNewIssueDraft(d, "Created " + r.IssueKey + ".");
            ReportCreatedWithFailures(d, r);
        } else if (r.QueuedOfflineId > 0) {
            const char* const waits = smatchet::ui::WaitsForSettingsText(r.HeldForAccount, r.HeldForSite);
            FinishSentNewIssueDraft(d, waits != nullptr ? std::string()
                                       : savingToQueue  ? "Queued offline after create failure."
                                                        : "Offline detected; queued offline.");
            if (waits != nullptr) {
                SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.queued_offline", "Queued Offline"),
                                                      waits, ToastType::Warning);
            }
        } else if (savingToQueue && !IsAmbiguousCreateFailure(r)) {
            TellRowNotQueued(d, r.Error);
        } else {
            if (r.StagedLease) {                            // none after a launch that threw: the row still has its own
                s_rowChips.Hold = std::move(r.StagedLease); // until the draft is queued, sent again or discarded
            }
            d.newIssueMissingFieldIds = r.MissingFieldIds;
            if (IsOfflineQueueableFailure(r)) {
                // The tracker was unreachable and the automatic queue write failed: offer it again.
                d.gridEditSuccess.clear();
                d.gridEditError = "Create failed (" + r.Error + ") and queue offline failed.";
                d.newIssueQueueFallbackVisible = true;
                d.newIssueQueueFallbackError = r.Error;
                d.newIssueQueueFallbackAccount = r.QueuedAccount;
            } else {
                d.newIssueQueueFallbackVisible = false;
                d.newIssueQueueFallbackError.clear();
                d.gridEditSuccess.clear();
                std::string banner = r.Error;
                const std::string lower = ToLowerAsciiCopy(banner);
                if (lower.find("create issue failed") == std::string::npos) {
                    banner.insert(0, "Create issue failed: ");
                }
                if (IsAmbiguousCreateFailure(r)) {
                    banner.append(" ").append(kAmbiguousCreateHint);
                }
                d.gridEditError = std::move(banner);
            }
            NameRowSiteInError(d);
        }
    }
}

std::string NewIssueRowDraftScope(const AppController& app) {
    return RowDraftScopeForSite(app.FocusedCacheBackendKey());
}

// The row stays with the pane it was opened in (#3178). In that pane it waits, locked, while another tracker site is
// active; another pane does not draw it. Once its own pane is closed or shows another site, the row moves to whichever
// pane of its site has the focus.
void FollowNewIssueRowPane(const AppController& app, UiDrawSession& d) {
    if (!d.newIssueDraftActive || s_rowDraftKeep == RowDraftKeep::Undecided) {
        return;
    }
    if (!d.newIssueCreateInFlight && s_rowSiteKey != app.FocusedCacheBackendKey() && RowSiteHasFocus(app, d)) {
        AdoptFirstRowSite(app);
    }
    if (d.focusedPaneId == s_rowPaneId) {
        s_rowPaneShowsOtherSite = !RowSiteHasFocus(app, d);
        return;
    }
    const bool paneGone = FindGridPaneById(d.gridPanes, s_rowPaneId) == nullptr;
    if (paneGone || (s_rowPaneShowsOtherSite && RowSiteHasFocus(app, d))) {
        s_rowPaneId = d.focusedPaneId;
        s_rowPaneShowsOtherSite = !RowSiteHasFocus(app, d);
    }
}

bool NewIssueRowClosesWithView(const AppController& app, const UiDrawSession& d, const std::string& paneId) {
    return s_rowDraftKeep == RowDraftKeep::Undecided || (s_rowPaneId == paneId && RowSiteHasFocus(app, d));
}

bool TellNewIssueRowIsBusy(const AppController& app, const UiDrawSession& d) {
    const char* text = nullptr;
    if (d.newIssueCreateInFlight) {
        text = SmatchetLocalization::T("draft.wait_for_create", "Wait until the issue being created is done.");
    } else if (!d.newIssueDraftActive || s_rowDraftKeep == RowDraftKeep::Undecided) {
        return false;
    } else if (!RowSiteHasFocus(app, d)) {
        text = RowOtherSiteText();
    } else if (d.focusedPaneId != s_rowPaneId) {
        text = SmatchetLocalization::T("draft.other_pane",
                                       "A new issue is open in another grid pane. Create or cancel it there first.");
    } else {
        return false;
    }
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.new_issue", "New issue"), text,
                                          ToastType::Info);
    return true;
}

RowCloseOutcome KeepNewIssueRowDraftOnClose(const UiDrawSession& d) {
    const bool kept = d.newIssueDraftActive && s_rowDraftKeep == RowDraftKeep::Kept;
    if (d.newIssueDraftActive && d.newIssueCreateInFlight) {
        const std::string next = BuildRowDraftText(d, /*nextIssueOnly=*/true);
        // The result settles the entry. A row that is not kept gets one for text it did not send, unless another waits.
        smatchet::drafts::DraftEntry other;
        const bool ownsEntry =
            kept || (!next.empty() && !smatchet::drafts::Get(kNewIssueRowDraftSurface, s_rowDraftScope, other));
        s_rowDraftClosedInFlightScope = ownsEntry ? s_rowDraftScope : std::string();
        s_rowClosedNextIssue = d.cfg.CreateAnotherIssue ? next : std::string();
        // The queued entry this row was opened from is sent again once the row is gone: a kept copy would file it
        // twice.
        s_rowClosedText = d.newIssueDraft.ReplacesPending ? next : BuildRowDraftText(d);
        return RowCloseOutcome::StillCreating;
    }
    if (!kept) {
        return RowCloseOutcome::Lost;
    }
    SyncNewIssueRowDraft(d);
    return s_rowDraftSynced.empty() || !s_rowDraftStored ? RowCloseOutcome::Lost : RowCloseOutcome::Kept;
}

void SettleNewIssueCreateAtShutdown(UiDrawSession& d) {
    if (!d.newIssueCreateInFlight || !d.newIssueCreateFuture.valid()) {
        return;
    }
    const IssueCreateResult r =
        smatchet::ui::GetFutureOr(d.newIssueCreateFuture, smatchet::ui::CreateResultForFailedTask);
    if (d.newIssueDraftActive) {
        // As when a view change closes the row: that decides which text stays, also one typed for the next issue.
        (void)KeepNewIssueRowDraftOnClose(d);
        d.newIssueDiscardAsyncCreateResult = true;
    }
    d.newIssueCreateInFlight = false; // after the call above, which asks for it
    (void)SettleRowDraftCreate(r, d.newIssueDiscardAsyncCreateResult);
    d.newIssueDiscardAsyncCreateResult = false;
}

bool NewIssueRowDropZoneForTests(float& minY, float& maxY) {
    minY = s_lastDropZone.Min.y;
    maxY = s_lastDropZone.Max.y;
    return s_lastDropZoneSet;
}

void ForgetNewIssueRowDraft() {
    ResetRowDraftKeep();
    // The row is closed and reopened in one call ("Open as draft"): what the old draft was preparing must not land in
    // the new one.
    smatchet::ui::ForgetChips(s_rowChips);
}

void RenderNewIssueDraftRow(AppController& app, UiDrawSession& d, const std::vector<TicketGridColumn>& columns,
                            const TrackerConfig& cfg, const CachedTicket* lastVisibleTicket) {
    std::string catalogProject; // read with the fields: a worker can swap in another project's between two reads
    const std::shared_ptr<const std::vector<TrackerField>> catalogSnapshot = app.GetAvailableFields(catalogProject);
    const std::vector<TrackerField>& catalog = *catalogSnapshot;

    PollNewIssueCreateResult(d);
    FollowNewIssueRowPane(app, d);
    if (!d.newIssueDraftActive) {
        smatchet::ui::ForgetChips(s_rowChips); // closed without a discard: its files stay with whatever kept them
    }
    smatchet::ui::PollChips(app, s_rowChips, d.newIssueDraft.StagedAttachments);
    ClearWaitBannerWhenReady(d);

    const bool drawsRow =
        d.newIssueDraftActive && (s_rowDraftKeep == RowDraftKeep::Undecided || s_rowPaneId == d.focusedPaneId);
    if (!d.newIssueDraftActive) {
        ResetRowDraftKeep();
    }

    // Match one line of text + table cell Y padding.
    const float kNewIssueRowH = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
    ImGui::TableNextRow(0, kNewIssueRowH);

    if (!drawsRow) {
        DrawNewIssueInactiveCell(app, d, cfg, lastVisibleTicket); // with the row in another pane, a click says so
        return;
    }
    if (s_focusSummaryForNextIssue) {
        const NextIssueCaret caret = CaretForNextIssue();
        s_focusSummaryForNextIssue = caret == NextIssueCaret::Wait;
        d.newIssueFocusSummaryPending = caret == NextIssueCaret::Take;
    }
    // Before the project check below, so a kept entry's own project gets its catalog fetched.
    DecideNewIssueRowDraftKeep(app, d);

    // If the user changed the draft's project mid-session, kick a per-project catalog refresh
    // on a worker thread so the returned create-meta becomes per-project required-fields for the next
    // submit attempt — the UI thread cannot block on HTTP.
    if (RowSiteHasFocus(app, d)) {
        MaybeRefetchCatalogForProjectChange(app, d, cfg);
    }
    ResolveRowType(app, d, catalog, catalogProject);

    HandleDraftRowKeys(app, d);
    HandleDraftRowPaste(app, d);
    if (!d.newIssueDraftActive) {
        DrawNewIssueInactiveCell(app, d, cfg, lastVisibleTicket);
        return;
    }

    // Active draft: ID column gets Create/Cancel; other columns get per-field inputs.
    const std::unordered_set<std::string> missing(d.newIssueMissingFieldIds.begin(), d.newIssueMissingFieldIds.end());

    // Build the per-render set of required-field ids. Plane carries required-ness on the field
    // catalog itself, while Jira surfaces it on the active issue type's create-meta. Reading the
    // cached vector is a memory-only lookup with no disk hit, so it is safe to recompute every frame.
    const std::unordered_set<std::string> requiredIds = BuildDraftRequiredFieldIds(app, d);

    const bool caretWasPending = d.newIssueFocusSummaryPending;
    for (int colIndex = 0; colIndex < static_cast<int>(columns.size()); ++colIndex) {
        const auto& column = columns[static_cast<size_t>(colIndex)];
        ImGui::TableSetColumnIndex(colIndex);

        if (column.ColumnKind == TicketGridColumn::Kind::Id) {
            DrawDraftIdColumnCell(app, d);
            continue;
        }

        if (!RowSiteHasFocus(app, d)) {
            DrawLockedDraftCell(d, column.FieldId);
            continue;
        }
        DrawDraftFieldColumnCell(app, d, catalog, cfg, column, missing, requiredIds);
    }
    if (RowSiteHasFocus(app, d)) {
        HandleDraftRowDrop(app, d);
    }

    // The caret's move into Summary scrolls on its own and wins over a scroll asked for in the same frame: ask once
    // more. Also drops a request that no Id column took.
    d.newIssueScrollDraftRowIntoViewPending = caretWasPending && !d.newIssueFocusSummaryPending;
    SyncNewIssueRowDraft(d);
    // No Id column drew the popup this frame: drop the request rather than open it later.
    s_openDiscardConfirmPending = false;
}
