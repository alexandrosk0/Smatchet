#include "SmatchetGridUiSupport.h"
#include "SmatchetNewIssueDraftUi_detail.h"

#include "AppController.h"
#include "ClipboardImagePure.h"
#include "ConfigManager.h"
#include "DraftStore.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "Ui/PendingActionSubmitAsync.h"
#include "Ui/SmatchetAttachmentChips.h"
#include "Ui/SmatchetComposerAssist.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetNewIssueDraftFields.h"
#include "ProjectResolver.h"
#include "TrackerGridFieldDisplay.h"
#include "TrackerHttpUtils.h"
#include "SmatchetFieldRender.h"
#include "SmatchetProjectPicker.h"
#include "SmatchetUiSession.h"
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
// The scope of a create still running for a kept row the user has since closed; its result settles it.
std::string s_rowDraftClosedInFlightScope;
// What was last handed to the draft store, and whether a row text input changed since.
std::string s_rowDraftSynced;
std::string s_rowDraftSyncedProject;
std::string s_rowDraftSyncedTypeId;
std::string s_rowDraftSyncedTypeName;
bool s_rowDraftDirty = false;

std::string BuildRowDraftText(const UiDrawSession& d) {
    nlohmann::json fields = nlohmann::json::object();
    ForEachTypedRowField(d, [&fields](const std::string& fieldId, const std::string& text) { fields[fieldId] = text; });
    if (fields.empty()) {
        return std::string(); // nothing typed: erases the kept entry
    }
    for (const std::string& fieldId : s_carriedOverFields) {
        const auto buf = d.newIssueDraftEditBufs.find(fieldId);
        if (buf != d.newIssueDraftEditBufs.end() && !TrimCopy(buf->second.c_str()).empty()) {
            fields[fieldId] = buf->second.c_str();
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
    s_rowDraftSynced.clear();
    s_rowDraftSyncedProject.clear();
    s_rowDraftSyncedTypeId.clear();
    s_rowDraftSyncedTypeName.clear();
    s_rowDraftDirty = false;
    s_rowDraftPending.clear();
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
        smatchet::drafts::Put(kNewIssueRowDraftSurface, s_rowDraftScope, s_rowDraftSynced);
        if (s_rowDraftSynced.empty()) {
            // Nothing kept any more, so nothing a later draft could be mistaken for.
            smatchet::drafts::Erase(kNewIssueRowMaybeCreatedSurface, s_rowDraftScope);
        }
    }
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
    smatchet::ui::composer::LatchPane(s_rowComposer, app.FocusedCacheBackendKey(),
                                      app.FocusedBackendSupportsMentions());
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

// A create finished: created or queued erases the entry it came from, one that may have gone through
// marks it, so the next restore says to check. Also when a view change closed the row meanwhile.
void SettleRowDraftCreate(const IssueCreateResult& r, bool rowClosedMeanwhile) {
    const std::string scope = rowClosedMeanwhile                     ? s_rowDraftClosedInFlightScope
                              : s_rowDraftKeep == RowDraftKeep::Kept ? s_rowDraftScope
                                                                     : std::string();
    s_rowDraftClosedInFlightScope.clear();
    if (r.Ok || r.QueuedOfflineId > 0) {
        EraseKeptRowDraft(scope);
    } else if (IsAmbiguousCreateFailure(r) && !scope.empty()) {
        smatchet::drafts::Put(kNewIssueRowMaybeCreatedSurface, scope, "1");
    }
}

// Cancel, "Discard draft" and Esc on an empty draft: close the row and drop everything typed.
void DiscardNewIssueDraft(UiDrawSession& d) {
    EraseOpenRowDraftAndReset();
    s_draftTextActiveId = 0;
    d.newIssueDraftActive = false;
    d.newIssueFocusSummaryPending = false;
    d.newIssueDraft = IssueDraft{};
    d.newIssueDraftEditBufs.clear();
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

void PrepareNewIssueDraftForSubmit(UiDrawSession& d) {
    for (auto& kv : d.newIssueDraftEditBufs) {
        d.newIssueDraft.FieldValues[kv.first] = std::string(kv.second.c_str());
    }
    s_sentFields = d.newIssueDraft.FieldValues;
    // Sync ParentKey from parent cell after flush; empty cell clears inherited ParentKey.
    auto parentIt = d.newIssueDraft.FieldValues.find("parent");
    if (parentIt != d.newIssueDraft.FieldValues.end() && !parentIt->second.empty()) {
        d.newIssueDraft.ParentKey = ParentHierarchyPure::ParentKeyFromFieldValue(parentIt->second);
        d.newIssueDraft.FieldValues.erase(parentIt);
    } else {
        if (parentIt != d.newIssueDraft.FieldValues.end()) {
            d.newIssueDraft.FieldValues.erase(parentIt);
        }
        d.newIssueDraft.ParentKey.clear();
    }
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
        d.newIssueDraftEditBufs.erase(buf);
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
    if (!draft.ParentKey.empty()) {
        draft.FieldValues["parent"] = draft.ParentKey; // the submit moved it out of the fields
    }
    s_rowDraftPending.clear();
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
    d.newIssueDraftEditBufs.clear();
}

// The draft as it is sent or queued: mention tokens stay only for the site whose people were listed. The open row
// keeps its own text.
IssueDraft NewIssueDraftForSend(const AppController& app, const UiDrawSession& d) {
    IssueDraft out = d.newIssueDraft;
    const auto it = out.FieldValues.find("description");
    if (it != out.FieldValues.end()) {
        it->second =
            smatchet::ui::composer::TextForSend(s_rowComposer, it->second, app.FocusedCacheBackendKey(), d.cfg);
    }
    return out;
}

// The "Queue offline" button: the user chose to queue after a failed create.
bool QueueNewIssueDraftOffline(AppController& app, UiDrawSession& d, const std::string& okMessage) {
    if (RowFilesPreparing()) {
        d.gridEditSuccess.clear();
        d.gridEditError = WaitPreparingText();
        return false;
    }
    PrepareNewIssueDraftForSubmit(d);
    std::string queueRefusal;
    IssueDraft failed = NewIssueDraftForSend(app, d);
    failed.QueuedAccount = d.newIssueQueueFallbackAccount; // not the account the settings name by now
    const std::int64_t qid = app.QueueCreateOffline(failed, d.newIssueSendKey, queueRefusal);
    if (qid <= 0) {
        d.gridEditSuccess.clear();
        d.gridEditError = queueRefusal.empty() ? std::string("Failed to queue offline.") : queueRefusal;
        d.newIssueQueueFallbackVisible = false;
        d.newIssueQueueFallbackError.clear();
        return false;
    }
    FinishSentNewIssueDraft(d, okMessage.empty() ? "Queued offline." : okMessage);
    return true;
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
    PrepareNewIssueDraftForSubmit(d);
    d.gridEditError.clear();
    d.newIssueQueueFallbackVisible = false;
    d.newIssueQueueFallbackError.clear();
    d.newIssueMissingFieldIds = IssueDraftHelpers::MissingRequiredFields(
        d.newIssueDraft, app.GetRequiredFieldSet(d.newIssueDraft.ProjectKey, d.newIssueDraft.IssueTypeId,
                                                 d.newIssueDraft.IssueTypeName));
    if (!d.newIssueMissingFieldIds.empty()) {
        d.gridEditSuccess.clear();
        std::vector<std::string> names =
            IssueDraftHelpers::MapFieldIdsToNames(d.newIssueMissingFieldIds, *app.GetAvailableFields());
        d.gridEditError = std::string(kMissingRequiredBanner) + JoinStrings(names, ", ");
    } else {
        // The worker takes its own lease. Two would keep the copies of a create that then succeeds.
        s_rowChips.Hold.reset();
        // Unreachable tracker: the create worker saves the draft to the offline queue (Quality Pillar 6).
        d.newIssueSendKey = app.FocusedCacheBackendKey();
        d.newIssueCreateFuture = app.CreateOrQueueIssueAsync(NewIssueDraftForSend(app, d));
        d.newIssueCreateInFlight = true;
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
        if (fixedSize > 0) {
            buf.resize((std::max)(fixedSize, buf.size() + 64), '\0');
        }
    }
    return buf;
}

// Inactive-row "+ New issue" cell: seeds a fresh draft from the last visible ticket.
void DrawNewIssueInactiveCell(AppController& app, UiDrawSession& d, const TrackerConfig& cfg,
                              const CachedTicket* lastVisibleTicket) {
    ImGui::TableSetColumnIndex(0);
    if (ImGui::SmallButton("+ New Issue")) { // P2-L5: match the header button label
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
        d.newIssueDraftEditBufs.clear();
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
    if (ImGui::Button("Add attachment...", buttonSize)) {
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
    if (projectMissing || preparing) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Create", draftActionBtn)) {
        TrySubmitNewIssueDraft(app, d);
    }
    const float createBottomY = ImGui::GetItemRectMax().y;
    if (projectMissing || preparing) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", projectMissing ? SmatchetLocalization::T("draft.project.submit_disabled_tooltip",
                                                                             "Pick a project")
                                                   : WaitPreparingText());
        }
    } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s", SmatchetLocalization::T("draft.create_tooltip", "Create the issue (Ctrl+Enter in any field)"));
    }
    DrawCreateAnotherCheckbox(d);
    const bool canOfferFallbackQueue = !disabled && d.newIssueQueueFallbackVisible;
    if (canOfferFallbackQueue) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.82f, 0.35f, 1.0f));
        ImGui::TextUnformatted("Create failed. Queue instead?");
        ImGui::PopStyleColor();
        ImGui::BeginDisabled(preparing);
        if (ImGui::Button("Queue offline", draftActionBtn) &&
            !QueueNewIssueDraftOffline(app, d, "Queued offline after create failure.")) {
            d.gridEditSuccess.clear();
            d.gridEditError = "Create failed (" + d.newIssueQueueFallbackError + ") and queue offline failed.";
        }
        ImGui::EndDisabled();
    }
    // P2-H4: Cancel is instant only while the draft is still empty seed data. Once the
    // user has typed a summary/description or staged attachments, the click routes
    // through a Discard/Keep confirm — up to 64 KB of writing should not die to one
    // stray click next to Create.
    if (ImGui::Button("Cancel", draftActionBtn)) {
        if (NewIssueDraftHasUserContent(d) || preparing) {
            ImGui::OpenPopup("Discard draft?##newissue_cancel_confirm");
        } else {
            DiscardNewIssueDraftAndFiles(app, d);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s",
                          SmatchetLocalization::T("draft.cancel_tooltip", "Discard the draft (Esc in any field)"));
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
        if (DrawDraftOptionCombo(app, d, field, fieldId, current)) {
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

} // namespace

// Poll the async create future (if ready) and fold its result into the draft/banner state.
void PollNewIssueCreateResult(UiDrawSession& d) {
    if (d.newIssueCreateInFlight && d.newIssueCreateFuture.valid() &&
        d.newIssueCreateFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        IssueCreateResult r =
            smatchet::ui::GetFutureOr(d.newIssueCreateFuture, smatchet::ui::CreateResultForFailedTask);
        d.newIssueCreateInFlight = false;
        // Created or queued, also when a view change closed the row meanwhile: the kept entry must not come
        // back on the next "+ New Issue", or the issue would be filed twice.
        SettleRowDraftCreate(r, d.newIssueDiscardAsyncCreateResult);
        if (d.newIssueDiscardAsyncCreateResult) {
            d.newIssueDiscardAsyncCreateResult = false;
            ReportCreatedWithAttachmentFailures(d, r);
        } else if (r.Ok) {
            FinishSentNewIssueDraft(d, "Created " + r.IssueKey + ".");
            ReportCreatedWithAttachmentFailures(d, r);
        } else if (r.QueuedOfflineId > 0) {
            const char* const waits = smatchet::ui::WaitsForSettingsText(r.HeldForAccount, r.HeldForSite);
            FinishSentNewIssueDraft(d, waits != nullptr ? std::string() : "Offline detected; queued offline.");
            if (waits != nullptr) {
                SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.queued_offline", "Queued Offline"),
                                                      waits, ToastType::Warning);
            }
        } else {
            s_rowChips.Hold = std::move(r.StagedLease); // until the draft is queued, sent again or discarded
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
        }
    }
}

std::string NewIssueRowDraftScope(const AppController& app) {
    const std::string key = app.FocusedCacheBackendKey();
    return key.empty() ? std::string("grid") : "grid|" + key;
}

bool KeepNewIssueRowDraftOnClose(const UiDrawSession& d) {
    if (!d.newIssueDraftActive || s_rowDraftKeep != RowDraftKeep::Kept) {
        return false;
    }
    if (d.newIssueCreateInFlight) {
        s_rowDraftClosedInFlightScope = s_rowDraftScope; // the create's result settles the entry
        return false;
    }
    SyncNewIssueRowDraft(d);
    return !s_rowDraftSynced.empty();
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
    const std::shared_ptr<const std::vector<TrackerField>> catalogSnapshot = app.GetAvailableFields();
    const std::vector<TrackerField>& catalog = *catalogSnapshot;

    PollNewIssueCreateResult(d);
    if (!d.newIssueDraftActive) {
        smatchet::ui::ForgetChips(s_rowChips); // closed without a discard: its files stay with whatever kept them
    }
    smatchet::ui::PollChips(app, s_rowChips, d.newIssueDraft.StagedAttachments);
    ClearWaitBannerWhenReady(d);

    // Match one line of text + table cell Y padding.
    const float kNewIssueRowH = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
    ImGui::TableNextRow(0, kNewIssueRowH);

    if (!d.newIssueDraftActive) {
        ResetRowDraftKeep();
        DrawNewIssueInactiveCell(app, d, cfg, lastVisibleTicket);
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
    MaybeRefetchCatalogForProjectChange(app, d, cfg);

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

        DrawDraftFieldColumnCell(app, d, catalog, cfg, column, missing, requiredIds);
    }
    HandleDraftRowDrop(app, d);

    // The caret's move into Summary scrolls on its own and wins over a scroll asked for in the same frame: ask once
    // more. Also drops a request that no Id column took.
    d.newIssueScrollDraftRowIntoViewPending = caretWasPending && !d.newIssueFocusSummaryPending;
    SyncNewIssueRowDraft(d);
    // No Id column drew the popup this frame: drop the request rather than open it later.
    s_openDiscardConfirmPending = false;
}
