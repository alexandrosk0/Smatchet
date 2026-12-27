#include "Ui/SmatchetOfflineQueueAccountUi.h"

#include "CachedTicketTypes.h"
#include "ConfigManager.h"
#include "Interfaces/IAppPendingActions.h"
#include "Json/BoundedJsonParse.h"
#include "OfflineFirstPure.h"
#include "PendingActionPolicyPure.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "Sync/HeldRowSend.h"
#include "Sync/TrackerAccountService.h"
#include "Tracker/TrackerFieldPayloadPure.h"
#include "Tracker/TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include "imgui.h"
#include "Ui/SmatchetDialogScope.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <map>
#include <string>
#include <utility>

namespace {

using smatchet::cache_keys::QueuedHold;
using smatchet::sync::HeldRowSend;
using smatchet::sync::HeldRowSendResult;

constexpr int kToastMs = 6000;
const char* const kPopup = "Send this change?##heldaccount";

/// A queued Linear row that waits for its account.
struct HeldRow {
    QueuedHold Hold = QueuedHold::None;
    bool CanShow = false;  ///< `Subject` and `Value` say what would be sent
    bool Offered = false;  ///< `Send` names the account that would send it
    bool NewIssue = false; ///< `Subject` is the team, not an issue
    HeldRowSend Send;
    std::string Subject; ///< the issue key, or the team of a create
    std::string Value;   ///< what it would write
};

using RowId = std::pair<SyncQueue, std::int64_t>;

/// What the rows below were built from: they are built again when any of it changes, never per frame.
struct Source {
    std::shared_ptr<const OfflineQueueSnapshot> Queues;
    std::shared_ptr<const PendingActionsSnapshot> Actions;
    std::shared_ptr<const std::vector<TrackerField>> Catalog;
    std::string CacheKey;
    std::string Account;
    std::vector<std::string> KnownKeys; ///< the identified API keys, as hashes with their workspace and user
};
Source s_source;
std::map<RowId, HeldRow> s_rows;

/// Whether the queues last seen hold a Linear row.
struct Scan {
    std::shared_ptr<const OfflineQueueSnapshot> Queues;
    std::shared_ptr<const PendingActionsSnapshot> Actions;
    bool AnyLinear = false;
};
Scan s_scan;

/// The row the user is asked about. A copy: the lists above change while the window is open.
struct Question {
    bool Open = false;
    bool JustAsked = false;
    HeldRow Row;
    std::string Workspace;
};
Question s_question;
bool s_noticeDrawn = false;
smatchet::ui::DialogScopeState s_dialog;

bool IsLinear(const std::string& cacheKey) { return smatchet::cache_keys::CacheBackendKeyKind(cacheKey) == "Linear"; }

const TrackerField* FindField(const std::vector<TrackerField>* catalog, const std::string& fieldId) {
    if (catalog == nullptr) {
        return nullptr;
    }
    const auto it = std::find_if(catalog->begin(), catalog->end(),
                                 [&fieldId](const TrackerField& field) { return field.Id == fieldId; });
    return it == catalog->end() ? nullptr : &*it;
}

bool DescribeEdit(const PendingFieldEditRecord& edit, const std::vector<TrackerField>* catalog, std::string& out) {
    std::string error;
    const nlohmann::json payload = smatchet::json_safe::ParseBounded(edit.FieldsPayloadJson, error);
    std::string value;
    if (!error.empty() || !TrackerFieldPayloadPure::TryDescribeQueuedFieldValueReadable(
                              edit.FieldId, FindField(catalog, edit.FieldId), payload, value)) {
        return false;
    }
    out = edit.FieldId + ": " + (value.empty() ? SmatchetLocalization::T("offline.account.empty", "(empty)") : value);
    return true;
}

void DescribeDraft(const std::string& payload, const TrackerConfig& cfg, HeldRow& row) {
    smatchet::sync::DraftWrite write;
    if (!smatchet::sync::DescribeDraftWrite(payload, s_source.Catalog.get(), cfg, write)) {
        return;
    }
    row.NewIssue = write.IssueKey.empty();
    row.Subject = row.NewIssue ? write.Team : write.IssueKey;
    if (row.Subject.empty()) {
        row.Subject = SmatchetLocalization::T("offline.account.own_team", "the team set in Preferences");
    }
    for (const std::string& line : write.Lines) {
        row.Value += (row.Value.empty() ? "" : "\n") + line;
    }
    row.CanShow = true;
}

bool DescribeAction(const PendingActionRecord& action, std::string& out) {
    PendingActionKind kind;
    if (!ParsePendingActionKind(action.Kind, kind)) {
        return false;
    }
    if (kind == PendingActionKind::CommentAdd) {
        std::int64_t queuedAt = 0;
        return smatchet::pendingaction::ParseCommentActionPayload(action.PayloadJson, out, queuedAt);
    }
    if (kind == PendingActionKind::AttachmentAdd) {
        smatchet::pendingaction::AttachmentActionPayload attachment;
        const bool read = smatchet::pendingaction::ParseAttachmentActionPayload(action.PayloadJson, attachment);
        out = attachment.FileName;
        return read;
    }
    if (kind == PendingActionKind::WatchAdd) {
        out = SmatchetLocalization::T("offline.account.watch", "Watch this issue");
        return true;
    }
    return false; // a worklog: Linear has none
}

void AddRow(HeldRow row, const TrackerConfig& cfg) {
    const HeldRowSend& send = row.Send;
    row.Hold = smatchet::cache_keys::ClassifyQueuedWrite(cfg, send.Row.BackendKey,
                                                         smatchet::sync::AccountMarkOf(send.Queue, send.Row));
    if (row.Hold == QueuedHold::None || row.Hold == QueuedHold::OtherSite) {
        return;
    }
    row.Offered = row.CanShow && smatchet::sync::OfferHeldRowSend(cfg, row.Send);
    const RowId id(row.Send.Queue, row.Send.Id);
    s_rows[id] = std::move(row);
}

void Rebuild(const TrackerConfig& cfg) {
    s_rows.clear();
    for (const PendingCreate& create : s_source.Queues->PendingCreates) {
        // A claimed one is being sent, or was cut off: replay settles it, whatever the account.
        if (!IsLinear(create.BackendKey) || create.ClaimedAtEpochSec != 0) {
            continue;
        }
        HeldRow row;
        row.Send.Queue = SyncQueue::Creates;
        row.Send.Id = create.Id;
        row.Send.Row = {create.BackendKey, std::string(), create.Payload};
        DescribeDraft(create.Payload, cfg, row);
        AddRow(std::move(row), cfg);
    }
    for (const PendingFieldEditRecord& edit : s_source.Queues->PendingEdits) {
        if (!IsLinear(edit.BackendKey) || edit.HasMergeConflict) {
            continue; // a conflict is resolved first
        }
        HeldRow row;
        row.Send.Queue = SyncQueue::FieldEdits;
        row.Send.Id = edit.Id;
        row.Send.Row = {edit.BackendKey, edit.QueuedAccount, edit.FieldsPayloadJson};
        row.Subject = edit.IssueKey;
        row.CanShow = DescribeEdit(edit, s_source.Catalog.get(), row.Value);
        AddRow(std::move(row), cfg);
    }
    for (const PendingActionRecord& action : s_source.Actions->Pending) {
        // One that may have arrived already is only checked with the account that sent it.
        if (!IsLinear(action.BackendKey) || action.State != PendingActionState::kPending) {
            continue;
        }
        HeldRow row;
        row.Send.Queue = SyncQueue::Actions;
        row.Send.Id = action.Id;
        row.Send.Row = {action.BackendKey, std::string(), action.PayloadJson};
        row.Subject = action.IssueKey;
        row.CanShow = DescribeAction(action, row.Value);
        AddRow(std::move(row), cfg);
    }
}

const HeldRow* FindRow(SyncQueue queue, std::int64_t id) {
    const auto it = s_rows.find(RowId(queue, id));
    return it == s_rows.end() ? nullptr : &it->second;
}

// Whether the row's button is drawn: always for an account nobody knows, and disabled while Linear is still asked.
bool HasButton(const HeldRow* row) {
    return row != nullptr && (row->Hold == QueuedHold::UnknownAccount || row->Hold == QueuedHold::NotIdentifiedYet);
}

const char* WhyNotOffered(const HeldRow& row) {
    if (row.Hold == QueuedHold::NotIdentifiedYet) {
        return SmatchetLocalization::T("offline.hold.not_identified",
                                       "Linear has not said yet which workspace and user the current API key belongs "
                                       "to.");
    }
    return SmatchetLocalization::T("offline.account.cannot_show",
                                   "Smatchet cannot show what this change would write, so it does not send it. Open a "
                                   "view of its workspace, or discard it.");
}

void Ask(const HeldRow& row) {
    s_question = Question();
    s_question.Open = true;
    s_question.JustAsked = true;
    s_question.Row = row;
}

void SendTooltip(const HeldRow& row) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", row.Offered
                                    ? SmatchetLocalization::T("offline.account.send", "Send with the current key...")
                                    : WhyNotOffered(row));
    }
}

void Say(const char* title, const char* body, ToastType type) {
    SmatchetToastManager::Instance().Push(title, body, type, kToastMs);
}

void SayNotSent(HeldRowSendResult result) {
    const char* const title = SmatchetLocalization::T("offline.account.not_sent", "Not sent");
    if (result == HeldRowSendResult::AccountChanged) {
        Say(title,
            SmatchetLocalization::T("offline.account.changed", "The Linear key or account changed. Nothing was sent."),
            ToastType::Warning);
    } else if (result == HeldRowSendResult::RowChanged) {
        Say(title,
            SmatchetLocalization::T("offline.account.gone",
                                    "This change was modified or removed meanwhile. Nothing was sent."),
            ToastType::Warning);
    } else if (result == HeldRowSendResult::Failed) {
        Say(title,
            SmatchetLocalization::T("offline.account.failed",
                                    "This change could not be read or saved in the local database. Nothing was sent."),
            ToastType::Error);
    }
}

// What became of the question while it was open: Queued while all is as it was asked.
HeldRowSendResult CheckQuestion(const TrackerConfig& cfg) {
    const HeldRowSend& asked = s_question.Row.Send;
    HeldRowSend now = asked;
    if (!smatchet::sync::OfferHeldRowSend(cfg, now) || now.CacheKey != asked.CacheKey || now.Account != asked.Account) {
        return HeldRowSendResult::AccountChanged;
    }
    const HeldRow* const row = FindRow(asked.Queue, asked.Id);
    const bool same = row != nullptr && row->Send.Row.BackendKey == asked.Row.BackendKey &&
                      row->Send.Row.Account == asked.Row.Account && row->Send.Row.Payload == asked.Row.Payload;
    return same ? HeldRowSendResult::Queued : HeldRowSendResult::RowChanged;
}

std::string WorkspaceName(const TrackerConfig& cfg) {
    const smatchet::linear_account::LinearAccount* const account =
        smatchet::linear_account::Find(cfg.LinearAccounts, smatchet::linear_account::KeyHashOf(cfg.LinearApiKey),
                                       smatchet::cache_keys::LinearApiHost(cfg));
    if (account == nullptr) {
        return std::string();
    }
    return account->WorkspaceName.empty() ? account->WorkspaceUrlName : account->WorkspaceName;
}

void DrawQuestionText() {
    const HeldRow& row = s_question.Row;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
    ImGui::TextUnformatted(
        SmatchetLocalization::Format("offline.account.body",
                                     "It will be sent to the Linear workspace \"%s\". Check that the issue belongs to "
                                     "it.",
                                     s_question.Workspace.c_str()));
    ImGui::Spacing();
    ImGui::TextDisabled("%s", row.NewIssue ? SmatchetLocalization::T("offline.account.team", "New issue in team")
                                           : SmatchetLocalization::T("offline.account.issue", "Issue"));
    const std::string subject = row.Subject.empty() ? "-" : row.Subject;
    ImGui::TextUnformatted(subject.data(), subject.data() + subject.size());
    ImGui::TextDisabled("%s", row.Send.Queue == SyncQueue::Actions
                                  ? SmatchetLocalization::T("offline.account.content", "Content")
                                  : SmatchetLocalization::T("offline.account.value", "New value"));
    ImGui::PopTextWrapPos();
    // A long comment scrolls: the buttons stay in view.
    const float width = ImGui::GetFontSize() * 32.0f;
    const float textHeight = ImGui::CalcTextSize(row.Value.c_str(), nullptr, false, width).y;
    const float height = (std::min)(textHeight, ImGui::GetFontSize() * 12.0f) + ImGui::GetStyle().WindowPadding.y * 2;
    if (ImGui::BeginChild("value", ImVec2(width, height), ImGuiChildFlags_Borders)) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(row.Value.data(), row.Value.data() + row.Value.size()); // as written, never translated
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
}

} // namespace

namespace SmatchetOfflineQueueAccountUi {

bool IsNeeded(const IAppPendingActions& app, const std::shared_ptr<const OfflineQueueSnapshot>& queues) {
    const std::shared_ptr<const PendingActionsSnapshot> actions = app.GetPendingActionsSnapshot();
    if (queues != s_scan.Queues || actions != s_scan.Actions) {
        s_scan.Queues = queues;
        s_scan.Actions = actions;
        const auto linear = [](const auto& row) { return IsLinear(row.BackendKey); };
        s_scan.AnyLinear = std::any_of(queues->PendingCreates.begin(), queues->PendingCreates.end(), linear) ||
                           std::any_of(queues->PendingEdits.begin(), queues->PendingEdits.end(), linear) ||
                           std::any_of(actions->Pending.begin(), actions->Pending.end(), linear);
        if (!s_scan.AnyLinear) {
            s_rows.clear();
            s_source = Source();
        }
    }
    return s_scan.AnyLinear || s_question.Open;
}

void Refresh(const IAppPendingActions& app, const std::shared_ptr<const OfflineQueueSnapshot>& queues,
             const TrackerConfig& cfg, const std::shared_ptr<const std::vector<TrackerField>>& catalog) {
    Source now;
    now.Queues = queues;
    now.Actions = app.GetPendingActionsSnapshot();
    now.Catalog = catalog;
    now.CacheKey = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    now.Account = smatchet::cache_keys::QueuedAccountMark(cfg, now.CacheKey);
    for (const smatchet::linear_account::LinearAccount& account : cfg.LinearAccounts) {
        now.KnownKeys.push_back(account.KeyHash + account.WorkspaceHash + account.UserHash);
    }
    const bool same = now.Queues == s_source.Queues && now.Actions == s_source.Actions &&
                      now.Catalog == s_source.Catalog && now.CacheKey == s_source.CacheKey &&
                      now.Account == s_source.Account && now.KnownKeys == s_source.KnownKeys;
    if (!same) {
        s_source = std::move(now);
        Rebuild(cfg);
    }
}

QueuedHold HoldOf(SyncQueue queue, std::int64_t id) {
    const HeldRow* const row = FindRow(queue, id);
    return row == nullptr ? QueuedHold::None : row->Hold;
}

const char* StateLabel(QueuedHold hold) {
    return hold == QueuedHold::NotIdentifiedYet ? SmatchetLocalization::T("offline.hold.waiting", "Waiting")
                                                : SmatchetLocalization::T("offline.hold.held", "Held");
}

void ShowTooltip(QueuedHold hold) {
    const char* text = "";
    switch (hold) {
    case QueuedHold::None:
    case QueuedHold::OtherSite:
        return;
    case QueuedHold::NoApiKey:
        text = SmatchetLocalization::T("offline.hold.no_key", "No Linear API key is set.");
        break;
    case QueuedHold::NotIdentifiedYet:
        text = SmatchetLocalization::T("offline.hold.not_identified",
                                       "Linear has not said yet which workspace and user the current API key belongs "
                                       "to.");
        break;
    case QueuedHold::OtherWorkspace:
        text = SmatchetLocalization::T("offline.hold.other_workspace",
                                       "Written for another Linear workspace. An API key of that workspace sends it; "
                                       "Discard deletes it.");
        break;
    case QueuedHold::OtherUser:
        text = SmatchetLocalization::T("offline.hold.other_user",
                                       "Written by another Linear user. An API key of that user sends it; Discard "
                                       "deletes it.");
        break;
    case QueuedHold::UnknownAccount:
        text = SmatchetLocalization::T("offline.hold.unknown_account",
                                       "Smatchet does not know which Linear account this was written with. \"Send with "
                                       "the current key\" shows it to you first; Discard deletes it.");
        break;
    }
    ImGui::SetTooltip("%s", text);
}

bool DrawSendButton(SyncQueue queue, std::int64_t id) {
    const HeldRow* const row = FindRow(queue, id);
    if (!HasButton(row)) {
        return false;
    }
    ImGui::BeginDisabled(!row->Offered);
    const std::string label = std::string(SmatchetLocalization::T("offline.account.send_short", "Send...")) + "##held";
    const bool clicked = ImGui::SmallButton(label.c_str());
    ImGui::EndDisabled();
    SendTooltip(*row);
    if (clicked && row->Offered) {
        Ask(*row);
    }
    return true;
}

void DrawSendMenuItem(SyncQueue queue, std::int64_t id) {
    const HeldRow* const row = FindRow(queue, id);
    if (!HasButton(row)) {
        return;
    }
    const std::string label =
        std::string(SmatchetLocalization::T("offline.account.send", "Send with the current key...")) + "###sendheld";
    const bool clicked = ImGui::MenuItem(label.c_str(), nullptr, false, row->Offered);
    if (!row->Offered) {
        SendTooltip(*row);
    }
    if (clicked) {
        Ask(*row);
    }
}

void DrawConfirmation(IAppPendingActions& app, const TrackerConfig& cfg) {
    if (s_question.JustAsked) {
        s_question.JustAsked = false;
        s_question.Workspace = WorkspaceName(cfg);
        if (s_question.Workspace.empty()) {
            s_question.Workspace = smatchet::cache_keys::DescribeCacheBackendKey(s_question.Row.Send.CacheKey);
        }
        ImGui::OpenPopup(kPopup);
    }
    if (!smatchet::ui::BeginDialog(s_dialog, kPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        // Not drawn: closed, or open but skipped this frame (a minimized viewport), which is not a close.
        if (!ImGui::IsPopupOpen(SmatchetLocalization::WindowTitleFromSource(kPopup))) {
            s_question = Question();
        }
        return;
    }
    const HeldRowSendResult still = s_question.Open ? CheckQuestion(cfg) : HeldRowSendResult::RowChanged;
    if (still != HeldRowSendResult::Queued) {
        SayNotSent(still);
        ImGui::CloseCurrentPopup();
        smatchet::ui::EndDialog(s_dialog);
        s_question = Question();
        return;
    }
    DrawQuestionText();
    const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::ConfirmFooter(
        s_dialog, smatchet::ui::ConsentFooter(SmatchetLocalization::T("offline.account.confirm", "Send")));
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        app.SendHeldRow(s_question.Row.Send, &SayNotSent); // a sent row leaves the list: that says enough
        ImGui::CloseCurrentPopup();
    }
    smatchet::ui::EndDialog(s_dialog);
}

void DrawAccountNotice(const TrackerConfig& cfg, const std::string& paneKey, TrackerConnectivityState state) {
    s_noticeDrawn = false;
    if (state == TrackerConnectivityState::ReachableAuthOrConfigError) {
        return; // Linear refuses the key: the connection banner says so, and waiting changes nothing
    }
    if (!IsLinear(paneKey) || !smatchet::sync::NeedsAccountIdentification(cfg)) {
        return;
    }
    const bool onItsOwnKey = paneKey == smatchet::cache_keys::UnidentifiedLinearCacheKey(
                                            cfg, smatchet::linear_account::KeyHashOf(cfg.LinearApiKey));
    if (state == TrackerConnectivityState::AuthenticatedReachable && onItsOwnKey) {
        return; // Linear works with the key and does not name its account: nothing left to wait for
    }
    std::string text =
        SmatchetLocalization::T("offline.account.checking", "Checking which Linear workspace this API key belongs to.");
    if (smatchet::offline::IsOfflineState(state)) {
        text += ' ';
        text += SmatchetLocalization::T("offline.account.wait", "Your changes wait until Linear answers.");
    }
    ImGui::TextWrapped("%s", text.c_str());
    s_noticeDrawn = true;
}

QuestionShown QuestionForTest() {
    return s_question.Open ? QuestionShown{s_question.Workspace, s_question.Row.Subject, s_question.Row.Value}
                           : QuestionShown();
}

bool NoticeDrawnForTest() { return s_noticeDrawn; }

} // namespace SmatchetOfflineQueueAccountUi
