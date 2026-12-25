#include "SmatchetGridUiSupport.h"
#include "DictationInsertionRouter.h"
#include "DraftStore.h"

#include "AppController.h"
#include <nlohmann/json.hpp> // fan-in Phase 2: AppController.h closed the transitive json door (json_fwd); this TU uses nlohmann::json directly.
#include "ConfigManager.h"
#include "IssueDraft.h"
#include "Logger.h"
#include "Json/BoundedJsonParse.h"
#include "MarkdownConvert.h"
#include "MarkdownPreviewRender.h"
#include "OfflineFieldConflictPolicy.h"
#include "TextMerge.h"
#include "TrackerHttpUtils.h"
#include "SmatchetHelpMarker.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "SmatchetToast.h"
#include "Ui/BusyToken.h"
#include "Ui/ConflictResolveRun.h"
#include "Ui/GestureKeys.h"
#include "Ui/ComposerMentionPure.h"
#include "Ui/DialogKeysPure.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetOfflineQueueActionsUi.h"
#include "CacheBackendKeyPure.h"
#include "StringUtil.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "TrackerFieldValueUtils.h"
#include "Ui/SmatchetInlineError.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "Ui/SmatchetDialogScope.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

static std::string FormatEpochLocal(std::int64_t epochSec) {
    if (epochSec <= 0) {
        return "-";
    }
    const std::time_t tt = static_cast<std::time_t>(epochSec);
    std::tm tmLocal{};
#if defined(_WIN32)
    if (localtime_s(&tmLocal, &tt) != 0) {
        return "-";
    }
#else
    if (localtime_r(&tt, &tmLocal) == nullptr) {
        return "-";
    }
#endif
    char buf[64];
    const size_t n = std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tmLocal);
    if (n == 0) {
        return "-";
    }
    return std::string(buf, n);
}

static std::string BuildPayloadPreview(const std::string& payload, size_t maxChars) {
    std::string out;
    out.reserve((std::min)(payload.size(), maxChars));
    for (char ch : payload) {
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
        if (out.size() >= maxChars) {
            break;
        }
    }
    if (payload.size() > maxChars) {
        out += "...";
    }
    return out;
}

static float OfflineAuxTableOuterHeight(size_t rowCount) {
    const int visibleDataRows = static_cast<int>((std::min)(rowCount, size_t(10)));
    const ImGuiStyle& st = ImGui::GetStyle();
    const float headerH = ImGui::GetFrameHeightWithSpacing();
    const float rowH = ImGui::GetTextLineHeightWithSpacing();
    return headerH + static_cast<float>(visibleDataRows) * rowH + st.CellPadding.y * 2.0f + 2.0f;
}

static std::string ExtractBetweenKeys(const std::string& s, const std::string& startKey, const std::string& endKey) {
    const size_t p = s.find(startKey);
    if (p == std::string::npos) {
        return std::string();
    }
    const size_t a = p + startKey.size();
    if (endKey.empty()) {
        return s.substr(a);
    }
    const size_t b = s.find(endKey, a);
    if (b == std::string::npos) {
        return s.substr(a);
    }
    return s.substr(a, b - a);
}

static std::string DeadLetterActionFromLastError(const std::string& lastError) {
    return ExtractBetweenKeys(lastError, "action=", " stage=");
}

static std::string DeadLetterStageFromLastError(const std::string& lastError) {
    return ExtractBetweenKeys(lastError, "stage=", " reason=");
}

static std::string DeadLetterDetailFromLastError(const std::string& lastError) {
    return ExtractBetweenKeys(lastError, "detail=", "");
}

static std::string BuildDeadLetterRowTsv(const DeadPendingCreate& row) {
    const std::string createdAt = FormatEpochLocal(row.CreatedAtEpochSec);
    const std::string archivedAt = FormatEpochLocal(row.ArchivedAtEpochSec);
    const std::string action = DeadLetterActionFromLastError(row.LastError);
    const std::string stage = DeadLetterStageFromLastError(row.LastError);
    const std::string detailRaw = DeadLetterDetailFromLastError(row.LastError);
    const std::string detailCol = detailRaw.empty() ? row.LastError : detailRaw;
    std::string out;
    out.reserve(256 + row.LastError.size() + row.Payload.size());
    out += std::to_string(static_cast<long long>(row.DeadId));
    out += '\t';
    out += std::to_string(static_cast<long long>(row.OriginalId));
    out += '\t';
    out += std::to_string(row.Attempts);
    out += '\t';
    out += TsvCopyCellOrDash(row.TerminalReason);
    out += '\t';
    out += TsvCopyCellOrDash(action);
    out += '\t';
    out += TsvCopyCellOrDash(stage);
    out += '\t';
    out += TsvCopyCellOrDash(detailCol);
    out += '\t';
    out += TsvCopyCell(createdAt);
    out += '\t';
    out += TsvCopyCell(archivedAt);
    out += '\t';
    out += TsvCopyCell(row.Payload);
    return out;
}

static void ArmDeadLetterPanelStatus(UiDrawSession& d, const std::string& msg) {
    d.deadLetterPanelStatus = msg;
    d.deadLetterPanelStatusHasClearDeadline = true;
    d.deadLetterPanelStatusClearAt = std::chrono::steady_clock::now() + std::chrono::seconds(15);
}

static void ArmOfflineQueuePanelStatus(UiDrawSession& d, const std::string& msg) {
    d.offlineQueuePanelStatus = msg;
    d.offlineQueuePanelStatusHasClearDeadline = true;
    d.offlineQueuePanelStatusClearAt = std::chrono::steady_clock::now() + std::chrono::seconds(15);
}

// A queued description keeps its mention tokens only in a row of the pane it was queued for.
static void KeepMentionsOfPane(IssueDraft& draft, const std::string& rowKey, const std::string& paneKey) {
    const auto it = draft.FieldValues.find("description");
    if (it != draft.FieldValues.end()) {
        it->second = smatchet::ui::composer::MentionTextFromStore(it->second, rowKey, paneKey);
    }
}

// Both "Open as draft" paths (a waiting create and a failed one) take the "+ New Issue" row over. False, with a status
// line, while the row's own create is still running; a create that has just finished settles its row first.
static bool ReleaseRowForQueuedDraft(UiDrawSession& d, void (*armStatus)(UiDrawSession&, const std::string&)) {
    if (d.newIssueCreateInFlight && d.newIssueCreateFuture.valid() &&
        d.newIssueCreateFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        armStatus(d, "Open as draft: wait for the in-flight Create to finish, or cancel from the grid.");
        return false;
    }
    PollNewIssueCreateResult(d);
    CancelUnfinishedNewIssueForGridChange(d);
    return true;
}

static void OpenDeadLetterRowAsNewIssueDraft(UiDrawSession& d, const DeadPendingCreate& row,
                                             const std::string& paneKey) {
    if (!ReleaseRowForQueuedDraft(d, ArmDeadLetterPanelStatus)) {
        return;
    }

    IssueDraft parsed;
    std::string err;
    if (!IssueDraftHelpers::FromJson(row.Payload, parsed, err)) {
        ArmDeadLetterPanelStatus(d, std::string("Open as draft: JSON parse failed: ") + err);
        return;
    }
    if (!parsed.ParentKey.empty() && parsed.FieldValues.find("parent") == parsed.FieldValues.end()) {
        parsed.FieldValues["parent"] = parsed.ParentKey;
    }
    IssueDraftHelpers::MakeFreshCreate(parsed);
    if (!parsed.IssueTypeId.empty()) {
        parsed.FieldValues["issuetype"] = parsed.IssueTypeId;
    } else if (!parsed.IssueTypeName.empty()) {
        parsed.FieldValues["issuetype"] = parsed.IssueTypeName;
    }
    if (!parsed.ProjectKey.empty()) {
        parsed.FieldValues["project"] = parsed.ProjectKey;
    }

    KeepMentionsOfPane(parsed, row.BackendKey, paneKey);
    d.newIssueDraft = std::move(parsed);
    d.newIssueDraftActive = true;
    d.newIssueDraftEditBufs.clear();
    d.newIssueMissingFieldIds.clear();
    d.newIssueCreateInFlight = false;
    d.newIssueDiscardAsyncCreateResult = false;

    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "Loaded archived offline create (id %lld) into new-issue draft — fix parent/type, then "
                  "Create or queue offline.",
                  static_cast<long long>(row.DeadId));
    ArmDeadLetterPanelStatus(d, buf);
}

static void OpenPendingCreateRowAsNewIssueDraft(UiDrawSession& d, const PendingCreate& row,
                                                const std::string& paneKey) {
    if (!ReleaseRowForQueuedDraft(d, ArmOfflineQueuePanelStatus)) {
        return;
    }

    IssueDraft parsed;
    std::string err;
    if (!IssueDraftHelpers::FromJson(row.Payload, parsed, err)) {
        ArmOfflineQueuePanelStatus(d, std::string("Open as draft: JSON parse failed: ") + err);
        return;
    }
    if (!parsed.ParentKey.empty() && parsed.FieldValues.find("parent") == parsed.FieldValues.end()) {
        parsed.FieldValues["parent"] = parsed.ParentKey;
    }
    IssueDraftHelpers::MakeFreshCreate(parsed);
    if (!parsed.IssueTypeId.empty()) {
        parsed.FieldValues["issuetype"] = parsed.IssueTypeId;
    } else if (!parsed.IssueTypeName.empty()) {
        parsed.FieldValues["issuetype"] = parsed.IssueTypeName;
    }
    if (!parsed.ProjectKey.empty()) {
        parsed.FieldValues["project"] = parsed.ProjectKey;
    }

    KeepMentionsOfPane(parsed, row.BackendKey, paneKey);
    d.newIssueDraft = std::move(parsed);
    d.newIssueDraftActive = true;
    d.newIssueDraftEditBufs.clear();
    d.newIssueMissingFieldIds.clear();
    d.newIssueCreateInFlight = false;
    d.newIssueDiscardAsyncCreateResult = false;

    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "Loaded queued offline create (id %lld) into new-issue draft — fix fields, then Create "
                  "or leave queued.",
                  static_cast<long long>(row.Id));
    ArmOfflineQueuePanelStatus(d, buf);
}

static std::string BuildPendingQueueRowTsv(const PendingCreate& row) {
    const std::string createdAt = FormatEpochLocal(row.CreatedAtEpochSec);
    std::string out;
    out.reserve(128 + row.LastError.size() + row.Payload.size());
    out += std::to_string(static_cast<long long>(row.Id));
    out += '\t';
    out += std::to_string(row.Attempts);
    out += '\t';
    out += TsvCopyCellOrDash(row.LastError);
    out += '\t';
    out += TsvCopyCell(createdAt);
    out += '\t';
    out += TsvCopyCell(row.Payload);
    return out;
}

enum class UnifiedOfflineKind { PendingCreate, DeadCreate, PendingFieldEdit, DeadFieldEdit };

struct UnifiedOfflineRow {
    std::string key;
    UnifiedOfflineKind kind = UnifiedOfflineKind::PendingCreate;
    std::string state;
    std::string type;
    std::int64_t dbId = 0;
    std::int64_t originalId = 0;
    std::string issue;
    std::string field;
    int attempts = 0;
    std::string terminalReason;
    std::string lastError;
    std::int64_t createdEpoch = 0;
    std::int64_t archivedEpoch = 0;
    std::string payload;
    bool hasMergeConflict = false;
    std::string conflictContextJson;
    /// Backend namespace the row was queued against (multi-grid Slice 1c). Flows from the
    /// PendingCreate / PendingFieldEditRecord / Dead* structs; rows whose backend has no live
    /// context stay queued and this tag attributes them.
    std::string backendKey;
};

static std::string MakeUnifiedOfflineRowKey(UnifiedOfflineKind kind, std::int64_t dbId) {
    switch (kind) {
    case UnifiedOfflineKind::PendingCreate:
        return std::string("PC:") + std::to_string(dbId);
    case UnifiedOfflineKind::DeadCreate:
        return std::string("DC:") + std::to_string(dbId);
    case UnifiedOfflineKind::PendingFieldEdit:
        return std::string("PF:") + std::to_string(dbId);
    case UnifiedOfflineKind::DeadFieldEdit:
        return std::string("DF:") + std::to_string(dbId);
    }
    return {};
}

static std::vector<UnifiedOfflineRow> BuildUnifiedOfflineRows(const std::vector<PendingCreate>& pendingCreates,
                                                              const std::vector<DeadPendingCreate>& deadCreates,
                                                              const std::vector<PendingFieldEditRecord>& pendingEdits,
                                                              const std::vector<DeadPendingFieldEdit>& deadEdits) {
    std::vector<UnifiedOfflineRow> rows;
    rows.reserve(pendingCreates.size() + deadCreates.size() + pendingEdits.size() + deadEdits.size());

    for (const PendingCreate& row : pendingCreates) {
        UnifiedOfflineRow u;
        u.kind = UnifiedOfflineKind::PendingCreate;
        u.key = MakeUnifiedOfflineRowKey(u.kind, row.Id);
        u.state = "Queued";
        u.type = "Issue create";
        u.dbId = row.Id;
        u.originalId = 0;
        u.attempts = row.Attempts;
        u.lastError = row.LastError;
        u.createdEpoch = row.CreatedAtEpochSec;
        u.archivedEpoch = 0;
        u.payload = IssueDraftHelpers::WithoutQueuedAccount(row.Payload);
        u.backendKey = row.BackendKey;
        rows.push_back(std::move(u));
    }
    for (const DeadPendingCreate& row : deadCreates) {
        UnifiedOfflineRow u;
        u.kind = UnifiedOfflineKind::DeadCreate;
        u.key = MakeUnifiedOfflineRowKey(u.kind, row.DeadId);
        u.state = "Failed";
        u.type = "Issue create";
        u.dbId = row.DeadId;
        u.originalId = row.OriginalId;
        u.attempts = row.Attempts;
        u.terminalReason = row.TerminalReason;
        u.lastError = row.LastError;
        u.createdEpoch = row.CreatedAtEpochSec;
        u.archivedEpoch = row.ArchivedAtEpochSec;
        u.payload = IssueDraftHelpers::WithoutQueuedAccount(row.Payload);
        u.backendKey = row.BackendKey;
        rows.push_back(std::move(u));
    }
    for (const PendingFieldEditRecord& row : pendingEdits) {
        UnifiedOfflineRow u;
        u.kind = UnifiedOfflineKind::PendingFieldEdit;
        u.key = MakeUnifiedOfflineRowKey(u.kind, row.Id);
        u.state = "Queued";
        u.type = "Field edit";
        u.dbId = row.Id;
        u.originalId = 0;
        u.issue = row.IssueKey;
        u.field = row.FieldId;
        u.attempts = row.Attempts;
        u.lastError = row.LastError;
        u.createdEpoch = row.CreatedAtEpochSec;
        u.archivedEpoch = 0;
        u.payload = row.FieldsPayloadJson;
        u.hasMergeConflict = row.HasMergeConflict;
        u.conflictContextJson = row.ConflictContextJson;
        u.backendKey = row.BackendKey;
        if (row.HasMergeConflict) {
            u.state = "Conflict";
        }
        rows.push_back(std::move(u));
    }
    for (const DeadPendingFieldEdit& row : deadEdits) {
        UnifiedOfflineRow u;
        u.kind = UnifiedOfflineKind::DeadFieldEdit;
        u.key = MakeUnifiedOfflineRowKey(u.kind, row.DeadId);
        u.state = "Failed";
        u.type = "Field edit";
        u.dbId = row.DeadId;
        u.originalId = row.OriginalId;
        u.issue = row.IssueKey;
        u.field = row.FieldId;
        u.attempts = row.Attempts;
        u.terminalReason = row.TerminalReason;
        u.lastError = row.LastError;
        u.createdEpoch = row.CreatedAtEpochSec;
        u.archivedEpoch = row.ArchivedAtEpochSec;
        u.payload = row.FieldsPayloadJson;
        u.backendKey = row.BackendKey;
        rows.push_back(std::move(u));
    }

    auto activityEpoch = [](const UnifiedOfflineRow& r) -> std::int64_t {
        if (r.kind == UnifiedOfflineKind::DeadCreate || r.kind == UnifiedOfflineKind::DeadFieldEdit) {
            return r.archivedEpoch;
        }
        return r.createdEpoch;
    };
    std::sort(rows.begin(), rows.end(), [&](const UnifiedOfflineRow& a, const UnifiedOfflineRow& b) {
        const std::int64_t ta = activityEpoch(a);
        const std::int64_t tb = activityEpoch(b);
        if (ta != tb) {
            return ta > tb;
        }
        if (a.kind != b.kind) {
            return static_cast<int>(a.kind) < static_cast<int>(b.kind);
        }
        return a.dbId > b.dbId;
    });
    return rows;
}

static std::string BuildPendingFieldEditRowTsv(const PendingFieldEditRecord& row) {
    const std::string createdAt = FormatEpochLocal(row.CreatedAtEpochSec);
    std::string out;
    out.reserve(160 + row.LastError.size() + row.FieldsPayloadJson.size());
    out += std::to_string(static_cast<long long>(row.Id));
    out += '\t';
    out += TsvCopyCell(row.IssueKey);
    out += '\t';
    out += TsvCopyCell(row.FieldId);
    out += '\t';
    out += std::to_string(row.Attempts);
    out += '\t';
    out += TsvCopyCellOrDash(row.LastError);
    out += '\t';
    out += TsvCopyCell(createdAt);
    out += '\t';
    out += TsvCopyCell(row.FieldsPayloadJson);
    return out;
}

static std::string BuildDeadFieldEditRowTsv(const DeadPendingFieldEdit& row) {
    const std::string createdAt = FormatEpochLocal(row.CreatedAtEpochSec);
    const std::string archivedAt = FormatEpochLocal(row.ArchivedAtEpochSec);
    std::string out;
    out.reserve(200 + row.TerminalReason.size() + row.LastError.size() + row.FieldsPayloadJson.size());
    out += std::to_string(static_cast<long long>(row.DeadId));
    out += '\t';
    out += std::to_string(static_cast<long long>(row.OriginalId));
    out += '\t';
    out += TsvCopyCell(row.IssueKey);
    out += '\t';
    out += TsvCopyCell(row.FieldId);
    out += '\t';
    out += std::to_string(row.Attempts);
    out += '\t';
    out += TsvCopyCellOrDash(row.TerminalReason);
    out += '\t';
    out += TsvCopyCellOrDash(row.LastError);
    out += '\t';
    out += TsvCopyCell(createdAt);
    out += '\t';
    out += TsvCopyCell(archivedAt);
    out += '\t';
    out += TsvCopyCell(row.FieldsPayloadJson);
    return out;
}

static std::string UnifiedOfflineRowLastErrorDisplay(const UnifiedOfflineRow& row) {
    if (row.kind == UnifiedOfflineKind::DeadCreate) {
        const std::string detail = DeadLetterDetailFromLastError(row.lastError);
        const std::string& show = detail.empty() ? row.lastError : detail;
        return show;
    }
    if (!row.terminalReason.empty()) {
        return row.terminalReason + (row.lastError.empty() ? std::string() : std::string(" — ") + row.lastError);
    }
    return row.lastError;
}

static std::string UnifiedOfflineLastErrorTooltip(const UnifiedOfflineRow& row) {
    if (row.kind == UnifiedOfflineKind::DeadCreate) {
        std::string s;
        if (!row.terminalReason.empty()) {
            s += row.terminalReason;
            s.push_back('\n');
        }
        const std::string action = DeadLetterActionFromLastError(row.lastError);
        const std::string stage = DeadLetterStageFromLastError(row.lastError);
        const std::string detail = DeadLetterDetailFromLastError(row.lastError);
        if (!action.empty()) {
            s += "action=";
            s += action;
            s.push_back('\n');
        }
        if (!stage.empty()) {
            s += "stage=";
            s += stage;
            s.push_back('\n');
        }
        if (!detail.empty()) {
            s += "detail=";
            s += detail;
        } else if (!row.lastError.empty()) {
            if (!s.empty() && s.back() != '\n') {
                s.push_back('\n');
            }
            s += row.lastError;
        }
        return s;
    }
    return UnifiedOfflineRowLastErrorDisplay(row);
}

static PendingCreate UnifiedOfflineToPendingCreate(const UnifiedOfflineRow& u) {
    PendingCreate pc;
    pc.Id = u.dbId;
    pc.Attempts = u.attempts;
    pc.LastError = u.lastError;
    pc.CreatedAtEpochSec = u.createdEpoch;
    pc.Payload = u.payload;
    pc.BackendKey = u.backendKey;
    return pc;
}

static DeadPendingCreate UnifiedOfflineToDeadPendingCreate(const UnifiedOfflineRow& u) {
    DeadPendingCreate dc;
    dc.DeadId = u.dbId;
    dc.OriginalId = u.originalId;
    dc.Attempts = u.attempts;
    dc.LastError = u.lastError;
    dc.CreatedAtEpochSec = u.createdEpoch;
    dc.ArchivedAtEpochSec = u.archivedEpoch;
    dc.TerminalReason = u.terminalReason;
    dc.Payload = u.payload;
    dc.BackendKey = u.backendKey;
    return dc;
}

static PendingFieldEditRecord UnifiedOfflineToPendingFieldEdit(const UnifiedOfflineRow& u) {
    PendingFieldEditRecord pf;
    pf.Id = u.dbId;
    pf.IssueKey = u.issue;
    pf.FieldId = u.field;
    pf.FieldsPayloadJson = u.payload;
    pf.Attempts = u.attempts;
    pf.LastError = u.lastError;
    pf.CreatedAtEpochSec = u.createdEpoch;
    return pf;
}

static DeadPendingFieldEdit UnifiedOfflineToDeadFieldEdit(const UnifiedOfflineRow& u) {
    DeadPendingFieldEdit df;
    df.DeadId = u.dbId;
    df.OriginalId = u.originalId;
    df.IssueKey = u.issue;
    df.FieldId = u.field;
    df.FieldsPayloadJson = u.payload;
    df.Attempts = u.attempts;
    df.LastError = u.lastError;
    df.CreatedAtEpochSec = u.createdEpoch;
    df.ArchivedAtEpochSec = u.archivedEpoch;
    df.TerminalReason = u.terminalReason;
    return df;
}

static std::string UnifiedOfflineRowClipboardLine(const UnifiedOfflineRow& u) {
    switch (u.kind) {
    case UnifiedOfflineKind::PendingCreate:
        return BuildPendingQueueRowTsv(UnifiedOfflineToPendingCreate(u));
    case UnifiedOfflineKind::DeadCreate:
        return BuildDeadLetterRowTsv(UnifiedOfflineToDeadPendingCreate(u));
    case UnifiedOfflineKind::PendingFieldEdit:
        return BuildPendingFieldEditRowTsv(UnifiedOfflineToPendingFieldEdit(u));
    case UnifiedOfflineKind::DeadFieldEdit:
        return BuildDeadFieldEditRowTsv(UnifiedOfflineToDeadFieldEdit(u));
    }
    return {};
}

// Persistent selection set for the unified offline-queue table. Single-instance panel,
// so a file-scope static is behaviour-identical to the former in-function static local.
static std::unordered_set<std::string> g_selectedOfflineRowKeys;

// Conflict rows whose "Discard my edit" is still inside its Undo window, audit finding #116 (plan:
// docs/plans/shipped/input-ux-w2-conflict-discard-undo.md). They stay queued, hidden from the panel, and are
// deleted when the toast settles. A conflict row never replays, so holding it is safe. UI thread only.
enum class HeldDiscardState {
    UndoWindow,    // the toast is live; Undo releases the row
    Deleting,      // a worker is deleting the row (#2984)
    AwaitingCache, // the toast settled while the local cache was withdrawn for a recreate; retried on draw
    Deleted,       // deleted; hidden until the published snapshot no longer has the row (no flicker)
};

struct HeldConflictDiscard {
    HeldDiscardState State = HeldDiscardState::UndoWindow;
    std::weak_ptr<ILookupCache> CacheAtDiscard; // the app's one local cache at the discard
};

static std::unordered_map<std::int64_t, HeldConflictDiscard> g_conflictDiscardHeld;

// True when `now` is the very cache object the discard saw (same owner, so an expired one never matches).
static bool IsCacheAtDiscard(const HeldConflictDiscard& held, const std::shared_ptr<ILookupCache>& now) {
    return !held.CacheAtDiscard.owner_before(now) && !now.owner_before(held.CacheAtDiscard);
}

// What the worker answered for a discard that settled.
static void FinishHeldConflictDiscard(UiDrawSession& d, std::int64_t id, FieldEditDiscardOutcome outcome) {
    const auto it = g_conflictDiscardHeld.find(id);
    if (it == g_conflictDiscardHeld.end()) {
        return;
    }
    switch (outcome) {
    case FieldEditDiscardOutcome::Deleted:
        it->second.State = HeldDiscardState::Deleted;
        break;
    case FieldEditDiscardOutcome::NoCache:
        it->second.State = HeldDiscardState::AwaitingCache;
        break;
    case FieldEditDiscardOutcome::OtherDatabase:
        LOG_INFO("offline: discard of conflicted edit id=%lld dropped, the local cache was recreated",
                 static_cast<long long>(id));
        g_conflictDiscardHeld.erase(it);
        break;
    case FieldEditDiscardOutcome::Failed:
        LOG_WARN("offline: discard of conflicted edit id=%lld failed; it stays queued", static_cast<long long>(id));
        g_conflictDiscardHeld.erase(it);
        ArmOfflineQueuePanelStatus(d, SmatchetLocalization::T("offline.conflict.discard_failed",
                                                              "The edit could not be discarded; it is still queued."));
        break;
    }
}

// Deletes a held discard whose toast settled, on a worker. If the cache is withdrawn (a recreate is running) the entry
// waits and is retried on the next panel draw. A cache that is a different object than at the discard means
// the database was recreated: its row ids are not the discarded one, so nothing is deleted. A failed delete
// releases the row (it stays a conflict, never replayed) and says so in the panel.
static void SettleHeldConflictDiscard(AppController& app, UiDrawSession& d, std::int64_t id) {
    const auto it = g_conflictDiscardHeld.find(id);
    if (it == g_conflictDiscardHeld.end()) {
        return;
    }
    if (!app.LookupCacheShared()) {
        it->second.State = HeldDiscardState::AwaitingCache;
        return;
    }
    it->second.State = HeldDiscardState::Deleting;
    UiDrawSession* const session = &d; // the app's one session: it outlives the main-thread queue
    app.DiscardFieldEditAsync(id, it->second.CacheAtDiscard, [session, id](FieldEditDiscardOutcome outcome) {
        FinishHeldConflictDiscard(*session, id, outcome);
    });
}

static bool IsHeldConflictDiscard(const UnifiedOfflineRow& row) {
    return row.kind == UnifiedOfflineKind::PendingFieldEdit && g_conflictDiscardHeld.count(row.dbId) != 0;
}

// Settles held discards that were waiting for the cache, forgets deleted ones the snapshot no longer has (or
// whose database was recreated since, as the new one numbers its rows from 1 again), then takes the rows still
// held out of the panel's rows.
static void DropHeldConflictDiscards(AppController& app, UiDrawSession& d, std::vector<UnifiedOfflineRow>& rows) {
    if (g_conflictDiscardHeld.empty()) {
        return;
    }
    std::unordered_set<std::int64_t> liveEditIds;
    for (const UnifiedOfflineRow& row : rows) {
        if (row.kind == UnifiedOfflineKind::PendingFieldEdit) {
            liveEditIds.insert(row.dbId);
        }
    }
    const std::shared_ptr<ILookupCache> cacheNow = app.LookupCacheShared();
    std::vector<std::int64_t> awaiting;
    for (auto it = g_conflictDiscardHeld.begin(); it != g_conflictDiscardHeld.end();) {
        const bool otherDatabase = cacheNow && !IsCacheAtDiscard(it->second, cacheNow);
        if (it->second.State == HeldDiscardState::Deleted && (liveEditIds.count(it->first) == 0 || otherDatabase)) {
            it = g_conflictDiscardHeld.erase(it);
            continue;
        }
        if (it->second.State == HeldDiscardState::AwaitingCache) {
            awaiting.push_back(it->first);
        }
        ++it;
    }
    for (const std::int64_t id : awaiting) {
        SettleHeldConflictDiscard(app, d, id);
    }
    rows.erase(std::remove_if(rows.begin(), rows.end(), IsHeldConflictDiscard), rows.end());
}

struct OfflineDrawCtx {
    AppController& app;
    UiDrawSession& d;
    std::vector<UnifiedOfflineRow>& rows;
    std::string hoveredKey;
    /// Cache keys of the live panes, read once per draw: a queued row under any other key is held (#2268).
    std::vector<std::string> liveCacheKeys;
};

static void PruneOfflineSelectionToLiveRows(const std::vector<UnifiedOfflineRow>& rows) {
    std::unordered_set<std::string> liveKeys;
    liveKeys.reserve(rows.size());
    for (const UnifiedOfflineRow& r : rows) {
        liveKeys.insert(r.key);
    }
    for (auto it = g_selectedOfflineRowKeys.begin(); it != g_selectedOfflineRowKeys.end();) {
        if (liveKeys.count(*it) == 0) {
            it = g_selectedOfflineRowKeys.erase(it);
        } else {
            ++it;
        }
    }
}

static void ExpireOfflinePanelStatus(UiDrawSession& d) {
    const auto now = std::chrono::steady_clock::now();
    if (d.offlineQueuePanelStatusHasClearDeadline && now >= d.offlineQueuePanelStatusClearAt) {
        d.offlineQueuePanelStatus.clear();
        d.offlineQueuePanelStatusHasClearDeadline = false;
    }
    if (d.deadLetterPanelStatusHasClearDeadline && now >= d.deadLetterPanelStatusClearAt) {
        d.deadLetterPanelStatus.clear();
        d.deadLetterPanelStatusHasClearDeadline = false;
    }
}

// Puts a row's delete in the request for the table that holds it.
static void AddRowDelete(OfflineRowActionRequest& request, const UnifiedOfflineRow& r) {
    switch (r.kind) {
    case UnifiedOfflineKind::PendingCreate:
        request.DeleteCreates.push_back(r.dbId);
        break;
    case UnifiedOfflineKind::DeadCreate:
        request.DeleteDeadCreates.push_back(r.dbId);
        break;
    case UnifiedOfflineKind::PendingFieldEdit:
        request.DeleteFieldEdits.push_back(r.dbId);
        break;
    case UnifiedOfflineKind::DeadFieldEdit:
        request.DeleteDeadFieldEdits.push_back(r.dbId);
        break;
    }
}

// Busy while a worker is changing the rows of an earlier action.
static smatchet::ui::BusyToken g_offlineRowAction;

// True, with the reason in the panel, when an earlier action has not finished: its rows are still on screen, and a
// second action on them would report failures.
static bool IsRowActionBusy(OfflineDrawCtx& ctx) {
    const bool running = g_offlineRowAction.IsBusy();
    if (running) {
        ctx.d.offlineQueuePanelStatus = "Still working on the last queue action...";
        ctx.d.offlineQueuePanelStatusHasClearDeadline = false;
    }
    return running;
}

// Runs the request on a worker, then reports "<before><changed><between><failed><after>" with `arm`.
// The texts are string literals.
static void RunRowAction(OfflineDrawCtx& ctx, OfflineRowActionRequest request, const char* before, const char* between,
                         const char* after, void (*arm)(UiDrawSession&, const std::string&)) {
    UiDrawSession* const session = &ctx.d; // the app's one session: it outlives the main-thread queue
    ctx.d.offlineQueuePanelStatus = "Working...";
    ctx.d.offlineQueuePanelStatusHasClearDeadline = false;
    const smatchet::ui::BusyToken::Held running = g_offlineRowAction.Begin();
    ctx.app.RunOfflineRowActionAsync(
        std::move(request), [session, running, before, between, after, arm](const OfflineRowActionResult& result) {
            g_offlineRowAction.End(); // now, not when the worker drops its copy of this callback
            session->offlineQueuePanelStatus.clear();
            arm(*session, before + std::to_string(result.Done) + between + std::to_string(result.Failed) + after);
        });
}

// Returns true and copies to the clipboard when at least one row was serialized.
static bool CopyOfflineSelectionToClipboard(OfflineDrawCtx& ctx, const std::string& fallbackKey) {
    std::string out;
    if (!g_selectedOfflineRowKeys.empty()) {
        for (const UnifiedOfflineRow& r : ctx.rows) {
            if (g_selectedOfflineRowKeys.count(r.key) == 0) {
                continue;
            }
            if (!out.empty()) {
                out.push_back('\n');
            }
            out += UnifiedOfflineRowClipboardLine(r);
        }
    } else if (!fallbackKey.empty()) {
        auto rIt = std::find_if(ctx.rows.begin(), ctx.rows.end(),
                                [&](const UnifiedOfflineRow& r) { return r.key == fallbackKey; });
        if (rIt != ctx.rows.end()) {
            out = UnifiedOfflineRowClipboardLine(*rIt);
        }
    }
    if (out.empty()) {
        return false;
    }
    ImGui::SetClipboardText(out.c_str());
    return true;
}

static void DrawOfflineQueueHeader(OfflineDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    ImGui::SeparatorText("Offline Queue");

    if (!d.offlineQueuePanelStatus.empty()) {
        ImGui::TextWrapped("%s", d.offlineQueuePanelStatus.c_str());
    }
    if (!d.deadLetterPanelStatus.empty()) {
        ImGui::TextWrapped("%s", d.deadLetterPanelStatus.c_str());
    }

    ImGui::TextDisabled(
        "Queued rows post automatically when the tracker is reachable. Failed rows stopped retrying "
        "(too many attempts or a validation error) until you retry them. Discard only deletes the local copy.");
}

// Discard-confirm staging (P2-M1): queued creates/edits are the ONLY copy of
// offline-authored work, so a discard whose target set contains pending rows is parked
// here and executed from the panel-level confirm modal instead of running on the click.
static std::vector<std::string> g_offlineDiscardConfirmKeys;
static bool g_offlineDiscardConfirmRequested = false;

static bool OfflineKeysContainPendingWork(const OfflineDrawCtx& ctx, const std::vector<std::string>& keys) {
    for (const UnifiedOfflineRow& r : ctx.rows) {
        if ((r.kind == UnifiedOfflineKind::PendingCreate || r.kind == UnifiedOfflineKind::PendingFieldEdit) &&
            std::find(keys.begin(), keys.end(), r.key) != keys.end()) {
            return true;
        }
    }
    return false;
}

static void DiscardOfflineRowKeys(OfflineDrawCtx& ctx, const std::vector<std::string>& keys) {
    if (IsRowActionBusy(ctx)) {
        return;
    }
    OfflineRowActionRequest request;
    for (const std::string& key : keys) {
        auto rIt =
            std::find_if(ctx.rows.begin(), ctx.rows.end(), [&](const UnifiedOfflineRow& r) { return r.key == key; });
        if (rIt != ctx.rows.end()) {
            AddRowDelete(request, *rIt);
        }
        g_selectedOfflineRowKeys.erase(key);
    }
    RunRowAction(ctx, std::move(request), "Discarded ", " row(s) (couldn't delete ", ").", ArmOfflineQueuePanelStatus);
}

// Routes a discard request: straight through for archived (dead) rows, via the confirm
// modal when any target row is still queued to replay (P2-M1).
static void RequestOfflineDiscard(OfflineDrawCtx& ctx, const std::vector<std::string>& keys) {
    if (keys.empty()) {
        return;
    }
    if (OfflineKeysContainPendingWork(ctx, keys)) {
        g_offlineDiscardConfirmKeys = keys;
        g_offlineDiscardConfirmRequested = true;
        return;
    }
    DiscardOfflineRowKeys(ctx, keys);
}

static void OnDiscardSelected(OfflineDrawCtx& ctx) {
    RequestOfflineDiscard(ctx,
                          std::vector<std::string>(g_selectedOfflineRowKeys.begin(), g_selectedOfflineRowKeys.end()));
}

static void OnClearArchivedDead(OfflineDrawCtx& ctx) {
    if (IsRowActionBusy(ctx)) {
        return;
    }
    OfflineRowActionRequest request;
    for (const UnifiedOfflineRow& r : ctx.rows) {
        if (r.kind == UnifiedOfflineKind::DeadCreate || r.kind == UnifiedOfflineKind::DeadFieldEdit) {
            AddRowDelete(request, r);
        }
    }
    RunRowAction(ctx, std::move(request), "Cleared failed rows: deleted ", " (couldn't delete ", ").",
                 ArmDeadLetterPanelStatus);
}

static void DrawOfflineQueueToolbar(OfflineDrawCtx& ctx) {
    if (ImGui::Button("Copy selected##unifiedoff")) {
        CopyOfflineSelectionToClipboard(ctx, std::string());
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard selected##unifiedoff")) {
        OnDiscardSelected(ctx);
    }
    ImGui::SameLine();
    if (ImGui::Button("Retry now##unifiedoff")) {
        ctx.d.offlineQueuePanelStatus = "Retrying queued changes now...";
        ctx.d.offlineQueuePanelStatusHasClearDeadline = false;
        // Restarts every queue's replay timer first, so a retry works while an outage pushed them out.
        ctx.app.RetryOfflineQueuesNow();
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear failed rows##unifiedoff")) {
        OnClearArchivedDead(ctx);
    }
}

enum OfflineCol {
    Col_Select = 0,
    Col_Action,
    Col_State,
    Col_Id,
    Col_OriginalId,
    Col_Issue,
    Col_Field,
    Col_Retries,
    Col_LastError,
    Col_ActivityTime,
    Col_Payload,
    Col_COUNT
};

static void DrawOfflineRowActionCell(const UnifiedOfflineRow& row) {
    if (row.kind == UnifiedOfflineKind::PendingCreate) {
        ImGui::TextDisabled("Queued create");
    } else if (row.kind == UnifiedOfflineKind::DeadCreate) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
        ImGui::TextUnformatted("Failed create - won't retry automatically");
        ImGui::PopStyleColor();
        // remove-global-project-key.md: surface a small badge for
        // rows the legacy-project sweep dead-lettered, so the user knows to restore
        // and pick a project rather than mistaking it for a transport failure.
        if (row.terminalReason == "legacy_missing_project") {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
            ImGui::TextUnformatted(SmatchetLocalization::T("offlineQueue.badge.missingProject", "missing project"));
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "%s", SmatchetLocalization::T("offlineQueue.badge.missingProject.tooltip",
                                                  "This queued create was missing a project after the "
                                                  "project-key migration. Restore and pick a project to retry."));
            }
        }
    } else if (row.kind == UnifiedOfflineKind::PendingFieldEdit) {
        if (row.hasMergeConflict) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.1f, 1.0f));
            ImGui::TextUnformatted("Conflict — edit suspended");
            ImGui::PopStyleColor();
        } else {
            ImGui::TextDisabled("Queued edit");
        }
    } else if (row.kind == UnifiedOfflineKind::DeadFieldEdit) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
        ImGui::TextUnformatted("Failed edit - won't retry automatically");
        ImGui::PopStyleColor();
    }
}

// Builds the set of rows the row-context-menu acts on: the current selection if the
// right-clicked row is part of it, otherwise just the right-clicked row.
static std::vector<UnifiedOfflineRow> CollectOfflineContextPicks(const std::vector<UnifiedOfflineRow>& rows,
                                                                 const UnifiedOfflineRow& row) {
    std::vector<UnifiedOfflineRow> picks;
    if (g_selectedOfflineRowKeys.count(row.key) > 0) {
        std::copy_if(rows.begin(), rows.end(), std::back_inserter(picks),
                     [](const UnifiedOfflineRow& r) { return g_selectedOfflineRowKeys.count(r.key) > 0; });
    } else {
        picks.push_back(row);
    }
    return picks;
}

static void OnContextCopyTsv(const std::vector<UnifiedOfflineRow>& picks) {
    std::string out;
    for (const auto& p : picks) {
        if (!out.empty()) {
            out.push_back('\n');
        }
        out += UnifiedOfflineRowClipboardLine(p);
    }
    if (!out.empty()) {
        ImGui::SetClipboardText(out.c_str());
    }
}

static void OnContextOpenDraft(UiDrawSession& d, const std::vector<UnifiedOfflineRow>& picks,
                               const std::string& paneKey) {
    const UnifiedOfflineRow* pick = nullptr;
    for (const auto& p : picks) {
        if (p.kind == UnifiedOfflineKind::PendingCreate || p.kind == UnifiedOfflineKind::DeadCreate) {
            pick = &p;
        }
    }
    if (pick) {
        if (pick->kind == UnifiedOfflineKind::PendingCreate) {
            OpenPendingCreateRowAsNewIssueDraft(d, UnifiedOfflineToPendingCreate(*pick), paneKey);
        } else {
            OpenDeadLetterRowAsNewIssueDraft(d, UnifiedOfflineToDeadPendingCreate(*pick), paneKey);
        }
    }
}

static void OnContextDiscard(OfflineDrawCtx& ctx, const std::vector<UnifiedOfflineRow>& picks) {
    std::vector<std::string> keys;
    keys.reserve(picks.size());
    for (const auto& p : picks) {
        keys.push_back(p.key);
    }
    RequestOfflineDiscard(ctx, keys);
}

// A failed create whose earlier send may have created the issue (its response was lost).
static bool IsDeadCreateMaybeLanded(const UnifiedOfflineRow& row) {
    return row.kind == UnifiedOfflineKind::DeadCreate && row.terminalReason == kAmbiguousCreateReason;
}

// `maybeLanded` picks which failed creates to restore: the ordinary retry never resends one that may
// already exist on the tracker; only the explicit "not on the tracker" action does.
static void OnContextRestoreDeadCreates(OfflineDrawCtx& ctx, const std::vector<UnifiedOfflineRow>& picks,
                                        bool maybeLanded) {
    if (IsRowActionBusy(ctx)) {
        return;
    }
    // Key-preserving restore (CR-951-1): route through AppController::RestoreDeadPendingCreates
    // so the row keeps its ORIGINAL backend_key — re-queueing via QueueCreateOffline would
    // re-stamp the focused context's key. The fresh-create scrub (ExistingIssueKey + issuekey/
    // key field values) lives inside LocalCacheManager::RestoreDeadPendingCreate's transaction.
    std::vector<std::int64_t> originalIds;
    for (const auto& p : picks) {
        if (p.kind != UnifiedOfflineKind::DeadCreate || IsDeadCreateMaybeLanded(p) != maybeLanded) {
            continue;
        }
        originalIds.push_back(p.originalId);
        g_selectedOfflineRowKeys.erase(p.key);
    }
    OfflineRowActionRequest request;
    request.RestoreCreates = std::move(originalIds);
    RunRowAction(ctx, std::move(request), "Restored dead creates to offline queue: ", " retrying, ", " failed.",
                 ArmOfflineQueuePanelStatus);
}

static void OnContextRestoreDeadEdits(OfflineDrawCtx& ctx, const std::vector<UnifiedOfflineRow>& picks) {
    if (IsRowActionBusy(ctx)) {
        return;
    }
    // Key-preserving restore (CR-951-1): the field-edit twin — QueueFieldEditOffline would
    // re-stamp the focused context's key AND drop the merge bases; the dedicated restore
    // keeps both.
    std::vector<std::int64_t> originalIds;
    for (const auto& p : picks) {
        if (p.kind != UnifiedOfflineKind::DeadFieldEdit) {
            continue;
        }
        originalIds.push_back(p.originalId);
        g_selectedOfflineRowKeys.erase(p.key);
    }
    OfflineRowActionRequest request;
    request.RestoreFieldEdits = std::move(originalIds);
    RunRowAction(ctx, std::move(request), "Restored dead edits to offline queue: ", " retrying, ", " failed.",
                 ArmOfflineQueuePanelStatus);
}

static bool IsResolvableConflictRow(const UnifiedOfflineRow& row) {
    return row.hasMergeConflict && row.kind == UnifiedOfflineKind::PendingFieldEdit;
}

// Every way into the conflict resolver goes through here: double-click, the context menu, Enter on the row.
static void RequestConflictResolve(UiDrawSession& d, const UnifiedOfflineRow& row) {
    d.conflictResolveDbId = row.dbId;
    d.conflictContextJson = row.conflictContextJson;
    d.conflictBackendKey = row.backendKey;
    d.conflictEditKey = OfflineFieldConflictPolicy::QueuedEditKey(row.backendKey, row.issue, row.field, row.payload);
    d.showConflictResolveModal = true;
}

// Enter or keypad Enter went down this frame with no modifier held (no key repeat).
static bool PlainEnterPressed() {
    const ImGuiIO& io = ImGui::GetIO();
    return !io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.KeySuper &&
           (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
}

static void DrawOfflineRowContextMenu(OfflineDrawCtx& ctx, const UnifiedOfflineRow& row) {
    UiDrawSession& d = ctx.d;
    std::vector<UnifiedOfflineRow> picks = CollectOfflineContextPicks(ctx.rows, row);

    if (ImGui::MenuItem("Copy fields to clipboard (TSV)")) {
        OnContextCopyTsv(picks);
    }

    const bool hasCreates = std::any_of(picks.begin(), picks.end(), [](const UnifiedOfflineRow& p) {
        return p.kind == UnifiedOfflineKind::PendingCreate || p.kind == UnifiedOfflineKind::DeadCreate;
    });
    if (hasCreates) {
        std::string act = (picks.size() == 1) ? "Open draft Issue Editor..." : "Open latest draft...";
        if (ImGui::MenuItem(act.c_str())) {
            OnContextOpenDraft(d, picks, ctx.app.FocusedCacheBackendKey());
        }
    }

    // Conflict resolution — only for a single pending field edit with a conflict.
    const bool singleConflict = picks.size() == 1 && IsResolvableConflictRow(picks[0]);
    if (singleConflict && ImGui::MenuItem("Resolve merge conflict...")) {
        RequestConflictResolve(d, picks[0]);
    }

    if (ImGui::MenuItem("Discard selected row(s)")) {
        OnContextDiscard(ctx, picks);
    }

    const bool hasRetryableDeadCreates = std::any_of(picks.begin(), picks.end(), [](const UnifiedOfflineRow& p) {
        return p.kind == UnifiedOfflineKind::DeadCreate && !IsDeadCreateMaybeLanded(p);
    });
    if (hasRetryableDeadCreates && ImGui::MenuItem("Retry failed create(s)")) {
        OnContextRestoreDeadCreates(ctx, picks, false);
    }
    const bool hasMaybeLandedCreates = std::any_of(picks.begin(), picks.end(), IsDeadCreateMaybeLanded);
    if (hasMaybeLandedCreates && ImGui::MenuItem("Not on the tracker: create again")) {
        OnContextRestoreDeadCreates(ctx, picks, true);
    }
    if (hasMaybeLandedCreates && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", "The response to these creates was lost, so the issue may already exist. Check the "
                                "tracker first: sending one that was created makes a duplicate.");
    }

    const bool hasDeadEdits = std::any_of(picks.begin(), picks.end(), [](const UnifiedOfflineRow& p) {
        return p.kind == UnifiedOfflineKind::DeadFieldEdit;
    });
    if (hasDeadEdits && ImGui::MenuItem("Retry failed edit(s)")) {
        OnContextRestoreDeadEdits(ctx, picks);
    }
}

static void DrawOfflineRowStateCell(OfflineDrawCtx& ctx, const UnifiedOfflineRow& row) {
    UiDrawSession& d = ctx.d;
    // A queued (not failed) row written for a site no live pane uses is held: replay keeps it (#2268).
    const bool queued =
        row.kind == UnifiedOfflineKind::PendingCreate || row.kind == UnifiedOfflineKind::PendingFieldEdit;
    const bool held = queued && smatchet::cache_keys::IsHeldCacheKey(row.backendKey, ctx.liveCacheKeys);
    ImGui::Selectable(held ? SmatchetOfflineQueueActionsUi::HeldStateLabel() : row.state.c_str(), false,
                      ImGuiSelectableFlags_SpanAllColumns);
    // Enter on the row under the keyboard cursor opens the resolver. Space and a single click keep only
    // placing the cursor on the row. The table must hold the keyboard itself: with the row menu or the
    // resolver open above it, or the keyboard in another pane, Enter is not this row's key.
    if (IsResolvableConflictRow(row) && ImGui::IsItemFocused() && ImGui::IsWindowFocused() && PlainEnterPressed()) {
        RequestConflictResolve(d, row);
    }
    if (held) {
        SmatchetOfflineQueueActionsUi::NoteHeldRowDrawn();
    }
    if (ImGui::IsItemHovered()) {
        if (held) {
            SmatchetOfflineQueueActionsUi::ShowHeldTooltip(row.backendKey);
        }
        ctx.hoveredKey = row.key;
        if (ImGui::IsMouseDoubleClicked(0) && IsResolvableConflictRow(row)) {
            RequestConflictResolve(d, row);
        }
    }
    const bool rightClicked = ImGui::BeginPopupContextItem("offRowCtx", ImGuiPopupFlags_MouseButtonRight);
    if (rightClicked) {
        ctx.hoveredKey = row.key;
        DrawOfflineRowContextMenu(ctx, row);
        ImGui::EndPopup();
    }
}

static void DrawOfflineRowPayloadTooltip(const UnifiedOfflineRow& row) {
    std::string md;
    try {
        std::string parseErr;
        const nlohmann::json j = smatchet::json_safe::ParseBounded(row.payload, parseErr);
        if (parseErr.empty() && j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                const auto& val = it.value();
                if (val.is_object() && val.value("type", std::string()) == "doc") {
                    md = MarkdownConvert::AdfToMarkdown(val);
                    break;
                }
                if (val.is_string()) {
                    bool fell = false;
                    md = MarkdownConvert::HtmlSubsetToMarkdown(val.get<std::string>(), &fell);
                    if (fell)
                        md = val.get<std::string>();
                    break;
                }
            }
        }
    } catch (...) { // catch-all-ok: JSON parse on pending-queue metadata
    }
    if (md.empty())
        md = BuildPayloadPreview(row.payload, 600);
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 48.0f);
    MarkdownPreviewRender::Options opts;
    opts.mode = MarkdownPreviewRender::Mode::Tooltip;
    opts.clickableLinks = false;
    opts.wrapWidth = ImGui::GetFontSize() * 48.0f;
    MarkdownPreviewRender::Render(md, opts);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

static void DrawOfflineQueueTableRow(OfflineDrawCtx& ctx, const UnifiedOfflineRow& row) {
    std::unordered_set<std::string>& selectedOfflineRowKeys = g_selectedOfflineRowKeys;

    if (ImGui::TableSetColumnIndex(Col_Select)) {
        bool sel = selectedOfflineRowKeys.count(row.key) > 0;
        if (ImGui::Checkbox("##check", &sel)) {
            if (sel) {
                selectedOfflineRowKeys.insert(row.key);
            } else {
                selectedOfflineRowKeys.erase(row.key);
            }
        }
        if (ImGui::IsItemHovered()) {
            ctx.hoveredKey = row.key;
        }
    }

    ImGui::TableSetColumnIndex(Col_Action);
    DrawOfflineRowActionCell(row);

    ImGui::TableSetColumnIndex(Col_State);
    DrawOfflineRowStateCell(ctx, row);

    ImGui::TableSetColumnIndex(Col_Id);
    ImGui::Text("%lld", static_cast<long long>(row.dbId));

    ImGui::TableSetColumnIndex(Col_OriginalId);
    if (row.originalId != 0) {
        ImGui::Text("%lld", static_cast<long long>(row.originalId));
    } else {
        ImGui::TextUnformatted("-");
    }
    ImGui::TableSetColumnIndex(Col_Issue);
    ImGui::TextUnformatted(row.issue.empty() ? "-" : row.issue.c_str());
    ImGui::TableSetColumnIndex(Col_Field);
    ImGui::TextUnformatted(row.field.empty() ? "-" : row.field.c_str());
    ImGui::TableSetColumnIndex(Col_Retries);
    ImGui::Text("%d", row.attempts);

    ImGui::TableSetColumnIndex(Col_LastError);
    {
        const std::string errShow = UnifiedOfflineRowLastErrorDisplay(row);
        const std::string errPreview = BuildPayloadPreview(errShow, 120);
        ImGui::TextUnformatted(errPreview.empty() ? "-" : errPreview.c_str());
        const std::string tip = UnifiedOfflineLastErrorTooltip(row);
        if (!tip.empty() && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tip.c_str());
        }
    }

    ImGui::TableSetColumnIndex(Col_ActivityTime);
    {
        const std::int64_t activityEpoch = row.archivedEpoch != 0 ? row.archivedEpoch : row.createdEpoch;
        ImGui::TextUnformatted(FormatEpochLocal(activityEpoch).c_str());
    }
    ImGui::TableSetColumnIndex(Col_Payload);
    {
        const std::string payloadPreview = BuildPayloadPreview(row.payload, 140);
        ImGui::TextUnformatted(payloadPreview.empty() ? "-" : payloadPreview.c_str());
        if (!row.payload.empty() && ImGui::IsItemHovered()) {
            DrawOfflineRowPayloadTooltip(row);
        }
    }
}

static void DrawOfflineQueueTable(OfflineDrawCtx& ctx) {
    std::vector<UnifiedOfflineRow>& rows = ctx.rows;

    const float tblH = OfflineAuxTableOuterHeight(rows.size());
    // keyboard-equivalent: ui.table.column_grow, ui.table.column_shrink
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                  ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_NoSavedSettings;
    if (ImGui::BeginTable("offlineQueueTbl", Col_COUNT, flags, ImVec2(0.0f, tblH))) {
        ImGui::TableSetupColumn("Select", ImGuiTableColumnFlags_WidthFixed, 50.0f);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 130.0f);
        ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("Id", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Original Id", ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn("Issue", ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("Retries", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Last Error Reason", ImGuiTableColumnFlags_WidthFixed, 180.0f);
        ImGui::TableSetupColumn("Activity Time", ImGuiTableColumnFlags_WidthFixed, 135.0f);
        ImGui::TableSetupColumn("Payload Preview", ImGuiTableColumnFlags_WidthFixed, 220.0f);
        ImGui::TableHeadersRow();

        for (size_t ri = 0; ri < rows.size(); ++ri) {
            const UnifiedOfflineRow& row = rows[ri];
            ImGui::PushID(static_cast<int>(ri));
            ImGui::TableNextRow();
            DrawOfflineQueueTableRow(ctx, row);
            ImGui::PopID();
        }
        ImGui::EndTable();
        smatchet::ui::ResizeTableColumnFromKeys("offlineQueueTbl");
    }
}

static void HandleOfflineCopyShortcut(OfflineDrawCtx& ctx) {
    const bool copyShortcut = ImGuiEffectiveKeyCtrl() && ImGui::IsKeyPressed(ImGuiKey_C, false);
    if (copyShortcut && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
        CopyOfflineSelectionToClipboard(ctx, ctx.hoveredKey);
    }
}

// Parsed view of conflict_context_json. `Kind` (text|scalar|unverified, ADR-0016) selects the
// modal branch; absent kind defaults to "text" for legacy rich rows. `Valid` is true ONLY when the
// JSON parsed as an object AND the resolved kind is one of the three known kinds — malformed JSON
// or an unknown kind yields Valid=false so the modal renders a NON-actionable read-only state
// with no Use Mine/Theirs/Force/Save buttons, never a resolvable text pane that could clobber the
// row with empty content. Pillar 3 graceful degradation rather than a destructive resolve.
struct ConflictModalCtx {
    std::string Kind = "text";
    std::string Mine;
    std::string Theirs;
    std::string Base;
    std::string RichKind = "adf";
    std::string FieldId;       ///< the field the queued edit is for ("" when the context predates it)
    std::string FieldKind;     ///< "sprint" when the queue service recorded it ("" otherwise, and in older contexts)
    bool MineKnown = true;     ///< false: `Mine` is empty because the queued value has no readable form (`scalar` only)
    std::string UntrustedMine; ///< with MineKnown false: what an older context recorded, never shown
    bool Valid = false;
};

static ConflictModalCtx ParseConflictModalCtx(const std::string& json) {
    ConflictModalCtx out;
    try {
        std::string parseErr;
        const nlohmann::json ctx = smatchet::json_safe::ParseBounded(json, parseErr);
        if (parseErr.empty() && ctx.is_object()) {
            // The context's text members and the value each keeps when the key is absent.
            struct TextMember {
                const char* Key;
                const char* Fallback;
                std::string ConflictModalCtx::*Member;
            };
            static const TextMember kMembers[] = {
                {"kind", "text", &ConflictModalCtx::Kind},        {"mine", "", &ConflictModalCtx::Mine},
                {"theirs", "", &ConflictModalCtx::Theirs},        {"base", "", &ConflictModalCtx::Base},
                {"richKind", "adf", &ConflictModalCtx::RichKind}, {"fieldId", "", &ConflictModalCtx::FieldId},
                {"fieldKind", "", &ConflictModalCtx::FieldKind},
            };
            for (const TextMember& m : kMembers) {
                out.*(m.Member) = ctx.value(m.Key, std::string(m.Fallback));
            }
            if (out.Kind == "scalar") {
                out.MineKnown = OfflineFieldConflictPolicy::RecordedMineIsQueuedValue(
                    ctx.contains("mineKnown"), ctx.value("mineKnown", false), ctx.contains("base"), out.Base, out.Mine);
                if (!out.MineKnown) {
                    out.UntrustedMine.swap(out.Mine);
                }
            }
            out.Valid = (out.Kind == "text" || out.Kind == "scalar" || out.Kind == "unverified");
        }
    } catch (...) { // catch-all-ok: malformed conflict context → Valid stays false (safe read-only render)
    }
    return out;
}

// A failed re-queue leaves the edit suspended and keeps the resolution available for retry.
static const char* const kConflictNotRequeued =
    "The edit could not be re-queued. Your resolution is still here; retry when ready.";
static const char* const kConflictRequeued = "Conflict resolved — edit re-queued for replay.";

// The resolution a worker is writing (#2984). Its answer is shown by the next draw, because closing the resolver needs
// its popup to be the current one.
static smatchet::ui::ConflictResolveRun g_conflictResolveRun;

// Keyboard state of the conflict resolver. Reset each time it opens (DrawOfflineConflictModal).
static bool g_conflictFocusFieldPending = false;        // one-shot: put the caret in the resolved field
static smatchet::ui::DialogScopeState g_conflictDialog; // the dialog scope's memory of the last frame's keyboard
static bool g_conflictEscUnsavedHint = false;           // Esc was pressed around a resolution that is not saved
static std::string g_conflictSeed;                      // the resolved field as opened: the "nothing typed" baseline
static bool g_conflictDraftRestored = false;            // the field opened with a resolution kept from a Cancel
static bool g_conflictPopupWasOpen = false;             // the resolver's popup was open at the end of the last draw

// A resolution that was typed and then cancelled, kept so that Cancel does not lose a hand merge. It lives
// in the draft store (DraftStore.h, surface "offline.conflict", scope = the queue id), so it also survives
// a restart. The entry's base is the queued edit (`conflictEditKey`) and the field as the resolver opened it then
// (`g_conflictSeed`): the text comes back only when both are the same (KeptResolutionBelongs), so it never lands
// on a conflict whose opening text has changed, nor on another edit that was given the same queue id later.
static const char* const kConflictDraftSurface = "offline.conflict";

static std::string ConflictDraftScope(std::int64_t dbId) { return std::to_string(static_cast<long long>(dbId)); }

// The text Cancel said is too long to keep. Cancel again drops that text and no other; empty when nothing was said.
static smatchet::ui::ConflictCancelWarning g_conflictCancelWarning;

static void ResetConflictKeyboardState() {
    g_conflictCancelWarning.Forget();
    g_conflictFocusFieldPending = false;
    g_conflictEscUnsavedHint = false;
    g_conflictDraftRestored = false;
    g_conflictSeed.clear();
}

// Room the resolved field leaves for typing and pasting, on top of the text it opens with: ImGui drops a paste that
// does not fit, and this is more than the text of any issue field.
constexpr std::size_t kConflictTypingRoom = 1024u * 1024u;

// Empties the field's buffer. The dictation router may hold a pointer to it, so it is told first.
static void ReleaseConflictText(UiDrawSession& d) {
    g_dictationRouter.UnregisterInputText(d.conflictResolveBuf.data());
    d.conflictResolveBuf.clear();
}

// The text is another one now, so "press Cancel again" no longer stands: the next Cancel checks it afresh.
static void ForgetConflictCancelWarning(UiDrawSession& d) {
    if (g_conflictCancelWarning.Shown()) {
        g_conflictCancelWarning.Forget();
        d.conflictResolveError.clear();
    }
}

// Puts `text` into the resolved field, whole (#112), with room to type. The buffer is only replaced when it is too
// small; no resize callback, because the dictation hook keeps the pointer each draw passes in.
static void SetConflictText(UiDrawSession& d, const std::string& text) {
    ForgetConflictCancelWarning(d);
    const std::size_t need = text.size() + 1;
    if (d.conflictResolveBuf.size() < need) {
        ReleaseConflictText(d);
        d.conflictResolveBuf.assign(need + kConflictTypingRoom, '\0');
    }
    std::memcpy(d.conflictResolveBuf.data(), text.c_str(), need);
}

enum class ConflictDraft { NothingTyped, Kept, TooLong };

// Keeps what the resolved field holds when it differs from what the resolver opened with.
static ConflictDraft KeepConflictDraft(const UiDrawSession& d) {
    if (d.conflictResolveDbId == 0 || d.conflictResolveBuf.empty()) {
        return ConflictDraft::NothingTyped;
    }
    const std::string typed(d.conflictResolveBuf.data());
    const std::string scope = ConflictDraftScope(d.conflictResolveDbId);
    if (typed == g_conflictSeed) {
        smatchet::drafts::Erase(kConflictDraftSurface, scope);
        return ConflictDraft::NothingTyped;
    }
    return smatchet::drafts::Put(kConflictDraftSurface, scope, typed,
                                 OfflineFieldConflictPolicy::KeptResolutionBase(d.conflictEditKey, g_conflictSeed))
               ? ConflictDraft::Kept
               : ConflictDraft::TooLong;
}

// On open, after the field is seeded: puts back the resolution kept for this edit, when the conflict
// still opens the way it did then. An older context whose `mine` is not trusted (ConflictModalCtx) used to open
// with that text and now opens empty: a resolution kept against it is still the user's.
static void RestoreConflictDraft(UiDrawSession& d, const ConflictModalCtx& ctx) {
    g_conflictDraftRestored = false;
    const std::string scope = ConflictDraftScope(d.conflictResolveDbId);
    smatchet::drafts::DraftEntry draft;
    if (!smatchet::drafts::Get(kConflictDraftSurface, scope, draft)) {
        return;
    }
    const bool sameConflict = OfflineFieldConflictPolicy::KeptResolutionBelongs(draft.Base, d.conflictEditKey,
                                                                                g_conflictSeed, ctx.UntrustedMine);
    if (d.conflictResolveBuf.empty() || !sameConflict) {
        smatchet::drafts::Erase(kConflictDraftSurface, scope);
        return;
    }
    SetConflictText(d, draft.Text);
    g_conflictDraftRestored = true;
}

// "Start over": the field goes back to what the resolver opens with, and the kept resolution is dropped.
static void DropConflictDraft(UiDrawSession& d) {
    smatchet::drafts::Erase(kConflictDraftSurface, ConflictDraftScope(d.conflictResolveDbId));
    g_conflictDraftRestored = false;
    g_conflictEscUnsavedHint = false;
    if (d.conflictResolveBuf.empty()) {
        return;
    }
    SetConflictText(d, g_conflictSeed);
    g_conflictFocusFieldPending = true;
}

static void FinishConflictModal(UiDrawSession& d, const char* statusMsg) {
    smatchet::drafts::Erase(kConflictDraftSurface, ConflictDraftScope(d.conflictResolveDbId));
    d.conflictResolveError.clear();
    ReleaseConflictText(d);
    d.conflictContextJson.clear();
    d.conflictBackendKey.clear();
    d.conflictEditKey.clear();
    d.conflictResolveDbId = 0;
    ResetConflictKeyboardState();
    ImGui::CloseCurrentPopup();
    if (statusMsg) {
        ArmOfflineQueuePanelStatus(d, statusMsg);
    }
}

// "Discard my edit": close the resolver and hold the row behind an undoable toast (#116). Undo shows it
// again; otherwise the toast's settle deletes it through DiscardFieldEditAsync, which writes the audit entry
// (ADR-0016: dead letters stay failures-only). See SettleHeldConflictDiscard for the cache-recreate cases.
// Known gap: a recreate that fails after closing the database reopens the same file as a new cache object,
// so the settle drops the delete and the edit comes back as a conflict row (no data lost; discard it again).
static void DiscardConflictEditWithUndo(AppController& app, UiDrawSession& d) {
    const std::int64_t id = d.conflictResolveDbId;
    FinishConflictModal(d, nullptr);
    if (id == 0) {
        return;
    }
    HeldConflictDiscard held;
    held.CacheAtDiscard = app.LookupCacheShared(); // LookupCacheShared is the app's one local cache
    g_conflictDiscardHeld[id] = held;
    AppController* const appPtr = &app;
    UiDrawSession* const dp = &d;
    SmatchetToastManager::Instance().PushUndoable(
        SmatchetLocalization::T("offline.conflict.discarded", "Edit discarded"),
        SmatchetLocalization::T("offline.conflict.discarded_body", "Undo puts it back in the offline queue."), 8000,
        [id]() {
            g_conflictDiscardHeld.erase(id);
            LOG_INFO("offline: discard of conflicted edit id=%lld undone", static_cast<long long>(id));
        },
        [appPtr, dp, id]() { SettleHeldConflictDiscard(*appPtr, *dp, id); });
}

static const char* ConflictTextTooLongText() {
    return SmatchetLocalization::T("offline.conflict.draft_too_long", "What you typed was too long to keep.");
}

// The resolver closes without a resolve: a resolution that was typed is kept for the next time this conflict
// is opened, and the panel says so. The edit stays queued.
static void KeepTypedAndResetConflict(UiDrawSession& d) {
    const ConflictDraft draft = KeepConflictDraft(d);
    ReleaseConflictText(d);
    ResetConflictKeyboardState();
    if (draft == ConflictDraft::TooLong) {
        ArmOfflineQueuePanelStatus(d, ConflictTextTooLongText());
    } else if (draft == ConflictDraft::Kept) {
        ArmOfflineQueuePanelStatus(d, SmatchetLocalization::T("offline.conflict.draft_saved",
                                                              "What you typed is saved, also if Smatchet closes. "
                                                              "Open the conflict again to go on with it."));
    }
}

// Cancel, Close, and Esc with nothing typed: close the resolver. A text too long for the draft store is not dropped
// on the first press: the resolver stays open and says so.
static void CancelConflictModal(UiDrawSession& d) {
    const std::string text = d.conflictResolveBuf.empty() ? std::string() : std::string(d.conflictResolveBuf.data());
    const bool warned = g_conflictCancelWarning.WarnedAbout(text);
    if (!warned && KeepConflictDraft(d) == ConflictDraft::TooLong) {
        g_conflictCancelWarning.Warn(text);
        d.conflictResolveError =
            SmatchetLocalization::T("offline.conflict.cancel_drops_text",
                                    "This text is too long to keep for later. Save it, or press Cancel again to "
                                    "close without it.");
        return;
    }
    ImGui::CloseCurrentPopup();
    KeepTypedAndResetConflict(d);
}

// True while the resolver's popup is open, also on a frame it is not drawn. The id goes through the same
// title transform as OpenPopup / BeginPopupModal (SmatchetLocalizedImGui.h), so it matches in every locale.
static bool ConflictResolverPopupOpen() {
    return ImGui::IsPopupOpen(SmatchetLocalization::WindowTitleFromSource("ResolveMergeConflict"));
}

// The hint after an Esc around a typed resolution makes the same promise as the Cancel message: Cancel keeps the
// text in the draft store, which outlives the app (#2510).
static const char* ConflictEscUnsavedHintText() {
    return SmatchetLocalization::T("offline.conflict.esc_unsaved_kept",
                                   "Your resolution is not saved. Save it, or click Cancel to come back to it "
                                   "later: it is kept, also if Smatchet closes.");
}

struct ConflictModalKeys {
    bool Save = false;      // Ctrl+Enter, in the panes that have a resolved field
    bool Close = false;     // an Esc that closes: nothing was typed
    bool UseMine = false;   // Alt+M, in the panes that offer Use Mine / Use Theirs
    bool UseTheirs = false; // Alt+T
};

// Reads the resolver's own keys. Call inside the modal before any of its items are drawn: a key the resolver
// takes must not also reach the field or button that has the keyboard. `fieldLabel` is the resolved field's
// label, or null in a pane that has none.
// - Esc and Ctrl+Enter are the dialog scope's (smatchet::ui::DialogReadKeys): only while the resolver itself
//   has the keyboard, so a popup above it keeps its keys. The resolved field is the one that counts as
//   being typed in: the Mine and Theirs panes are read-only fields that can hold the active item too, and a
//   click into one must not turn the next Esc into "leave the field".
// - Esc never throws typed text away. With the caret in the field and something typed, the first Esc only
//   leaves the field: what was typed stays (the field's own Esc would put back its text from before the caret
//   entered). The next Esc keeps the resolver open and says how to discard. With nothing typed, Esc closes.
// - Ctrl+Enter saves, in the panes that have a resolved field. The scope leaves the field first and drops nav
//   activation for the frame: ImGui activates the button under the keyboard cursor on Enter whatever the
//   modifiers, so Ctrl+Enter with the cursor on Use Theirs would otherwise resolve to the server's value.
// - Alt+M / Alt+T pick a side, as Use Mine / Use Theirs do, in the panes that have a resolved field. Both
//   chords in one frame pick neither, so a stray second key never decides.
static ConflictModalKeys ReadConflictModalKeys(const UiDrawSession& d, const char* fieldLabel) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool owns =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy);
    const ImGuiID fieldId = fieldLabel != nullptr ? ImGui::GetID(fieldLabel) : 0;
    const bool fieldActive = fieldId != 0 && g.ActiveId == fieldId;
    const bool nothingTyped = fieldLabel == nullptr || d.conflictResolveBuf.empty() ||
                              std::strcmp(d.conflictResolveBuf.data(), g_conflictSeed.c_str()) == 0;
    if (fieldActive) {
        g_conflictEscUnsavedHint = false;
    }
    // A pane with no resolved field has nothing to save: it leaves Ctrl+Enter alone.
    const smatchet::ui::DialogKeys dialogKeys =
        smatchet::ui::DialogReadKeys(g_conflictDialog, nothingTyped, fieldLabel != nullptr, fieldId);

    ConflictModalKeys keys;
    if (g_conflictResolveRun.InProgress()) {
        return keys; // taken, but not obeyed: the pane is disabled until the worker has answered
    }
    keys.Save = dialogKeys.Submit;
    const bool escCancels = dialogKeys.Esc == smatchet::dialogkeys::EscapeAction::Cancel;
    keys.Close = escCancels && nothingTyped;
    if (escCancels && !nothingTyped) {
        g_conflictEscUnsavedHint = true;
    }
    if (fieldLabel != nullptr && owns) {
        const bool mine = ImGui::IsKeyChordPressed(ImGuiMod_Alt | ImGuiKey_M);
        const bool theirs = ImGui::IsKeyChordPressed(ImGuiMod_Alt | ImGuiKey_T);
        keys.UseMine = mine && !theirs;
        keys.UseTheirs = theirs && !mine;
    }
    if (fieldActive && (keys.UseMine || keys.UseTheirs)) {
        ImGui::ClearActiveID();
    }
    return keys;
}

// Puts the caret in the resolved field, once per request; call right before the field. When the request
// waits, is dropped or is taken: smatchet::dialogkeys::ResolveCaretRequest. Here the Enter that is waited
// out is the one that opened the resolver from the row: repeated into the field it would save a value
// unasked, or type newlines into the text.
static void TakeConflictCaretRequest() {
    if (!g_conflictFocusFieldPending || g_conflictResolveRun.InProgress()) { // a disabled field takes no caret
        return;
    }
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const smatchet::dialogkeys::CaretRequest request = smatchet::dialogkeys::ResolveCaretRequest(
        ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter),
        g.MovingWindow != nullptr || ImGui::IsDragDropActive(),
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy));
    if (request == smatchet::dialogkeys::CaretRequest::Wait) {
        return;
    }
    g_conflictFocusFieldPending = false;
    if (request == smatchet::dialogkeys::CaretRequest::Take) {
        ImGui::SetKeyboardFocusHere();
    }
}

// Use Mine / Use Theirs, by click or by Alt+M / Alt+T, with each button naming its key. Shared by the text and
// the scalar panes, so the two keep the same keys. Calls `useMine` or `useTheirs`. One side per frame,
// and none once a resolution is on its way: a click on one button with the other's chord in the same frame
// resolves once, to the clicked side.
template <typename UseMine, typename UseTheirs>
static void DrawConflictPickButtons(const ConflictModalKeys& keys, UseMine&& useMine, UseTheirs&& useTheirs) {
    const bool mineClicked = smatchet::ui::KeyHintButton("Use Mine", "Alt+M", ImVec2(110, 0));
    ImGui::SameLine();
    const bool theirsClicked = smatchet::ui::KeyHintButton("Use Theirs", "Alt+T", ImVec2(110, 0));
    if (g_conflictResolveRun.InProgress()) {
        return;
    }
    if (mineClicked || (keys.UseMine && !theirsClicked)) {
        useMine();
    } else if (theirsClicked || keys.UseTheirs) {
        useTheirs();
    }
}

static void DrawConflictKeysHint(const char* key, const char* fallback) {
    ImGui::TextDisabled("%s", SmatchetLocalization::T(key, fallback));
}

// Writes the resolution on a worker. The popup and its editor buffer stay until the queue accepts it.
static void StartConflictResolve(AppController& app, UiDrawSession& d, FieldEditResolution resolution,
                                 const char* successMsg, std::string failureMsg, bool caretBackOnRefusal) {
    smatchet::ui::ConflictResolveRun::Pick pick;
    pick.DbId = d.conflictResolveDbId;
    pick.CaretBackOnRefusal = caretBackOnRefusal;
    pick.SuccessMsg = successMsg;
    pick.FailureMsg = std::move(failureMsg);
    const smatchet::ui::BusyToken::Held running = g_conflictResolveRun.Start(std::move(pick));
    if (!running) {
        return;
    }
    g_conflictCancelWarning.Forget(); // its message goes, so the next Cancel says it again
    d.conflictResolveError.clear();
    resolution.Id = d.conflictResolveDbId;
    app.ResolveFieldEditConflictAsync(std::move(resolution),
                                      [running](bool requeued) { g_conflictResolveRun.SetAnswer(requeued); });
}

static FieldEditResolution MakeResolution(const char* kind, const std::string& value = std::string(),
                                          const std::string& richKind = std::string()) {
    FieldEditResolution resolution;
    resolution.Kind = kind;
    resolution.Value = value;
    resolution.RichKind = richKind;
    return resolution;
}

// Shows the worker's answer, once. `resolverDrawn`: called inside the open resolver, after its pane.
static void ShowConflictResolveAnswer(UiDrawSession& d, bool resolverDrawn) {
    using Run = smatchet::ui::ConflictResolveRun;
    const Run::Answer answer = g_conflictResolveRun.TakeAnswer(resolverDrawn, d.conflictResolveDbId);
    if (answer.Where == Run::Place::Nowhere) {
        return;
    }
    if (answer.Where == Run::Place::Panel) {
        if (answer.Requeued) {
            smatchet::drafts::Erase(kConflictDraftSurface, ConflictDraftScope(answer.Of.DbId));
        }
        ArmOfflineQueuePanelStatus(
            d, smatchet::ui::PanelAnswerText(
                   answer.Requeued, answer.Of.SuccessMsg,
                   SmatchetLocalization::T("offline.conflict.not_requeued",
                                           "The edit could not be re-queued. It is still in the queue, as a conflict."),
                   d.offlineQueuePanelStatus, ConflictTextTooLongText()));
    } else if (answer.Requeued) {
        FinishConflictModal(d, answer.Of.SuccessMsg.c_str());
    } else {
        g_conflictCancelWarning.ShowRefusal(d.conflictResolveError, answer.Of.FailureMsg);
        if (answer.Of.CaretBackOnRefusal) {
            g_conflictFocusFieldPending = true; // back in the field, to fix it
        }
    }
}

// Use Mine: the queued edit is sent exactly as it was queued. What the pane shows is only a view of it (a text as
// Markdown), and converting that back can lose formatting.
static void KeepMyQueuedEdit(AppController& app, UiDrawSession& d, bool byKey) {
    StartConflictResolve(app, d, MakeResolution("scalar_mine"), kConflictRequeued, kConflictNotRequeued, byKey);
}

// Why Save is off (#113): under the text, and on the disabled button.
static const char* ConflictMarkersLeftText() {
    return SmatchetLocalization::T("offline.conflict.markers_left",
                                   "Remove the marker lines (<<<<<<<, ======= and >>>>>>>) before saving, or press "
                                   "Keep both.");
}

// Rich-text 3-way merge pane (legacy `kind:"text"`) — unchanged behaviour. Uses the orthogonal
// `richKind` (adf|html|markdown) for reconversion at resolve.
static void DrawConflictPaneText(OfflineDrawCtx& octx, const ConflictModalCtx& cc) {
    AppController& app = octx.app;
    UiDrawSession& d = octx.d;
    const ConflictModalKeys keys = ReadConflictModalKeys(d, "##CRResolved");

    const ImVec2 vp = ImGui::GetMainViewport()->Size;
    const float halfW = vp.x * 0.28f;
    const float paneH = vp.y * 0.22f;
    const float resolvedH = vp.y * 0.22f;

    ImGui::TextDisabled("Offline edit conflict — both you and the server changed this field concurrently.");
    ImGui::Spacing();

    ImGui::BeginGroup();
    ImGui::Text("Your edit (mine)");
    ImGui::InputTextMultiline("##CRMine", const_cast<char*>(cc.Mine.c_str()), cc.Mine.size() + 1, ImVec2(halfW, paneH),
                              ImGuiInputTextFlags_ReadOnly);
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::Text("Server version (theirs)");
    ImGui::InputTextMultiline("##CRTheirs", const_cast<char*>(cc.Theirs.c_str()), cc.Theirs.size() + 1,
                              ImVec2(halfW, paneH), ImGuiInputTextFlags_ReadOnly);
    ImGui::EndGroup();

    ImGui::Spacing();
    ImGui::Text("Resolved (edit to remove conflict markers):");
    if (d.conflictResolveBuf.empty()) {
        SetConflictText(d, std::string());
    }
    TakeConflictCaretRequest();
    if (ImGui::InputTextMultiline("##CRResolved", d.conflictResolveBuf.data(), d.conflictResolveBuf.size(),
                                  ImVec2(-FLT_MIN, resolvedH), ImGuiInputTextFlags_AllowTabInput)) {
        ForgetConflictCancelWarning(d);
    }

    const bool hasConflictMarkers =
        TextMerge::HasConflictMarkers(std::string(d.conflictResolveBuf.data()), cc.Mine, cc.Theirs);
    if (hasConflictMarkers) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.1f, 1.0f));
        ImGui::TextUnformatted(ConflictMarkersLeftText());
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();

    auto doResolve = [&](const std::string& resolvedMd, bool byKey) {
        StartConflictResolve(app, d, MakeResolution("text", resolvedMd, cc.RichKind), kConflictRequeued,
                             kConflictNotRequeued, byKey);
    };

    DrawConflictPickButtons(keys, [&] { KeepMyQueuedEdit(app, d, false); }, [&] { doResolve(cc.Theirs, false); });
    ImGui::SameLine();
    const bool saveEnabled = !hasConflictMarkers;
    if (!saveEnabled)
        ImGui::BeginDisabled();
    const bool saveClicked =
        smatchet::ui::KeyHintButton("Save resolved", smatchet::ui::CtrlEnterKeyName(), ImVec2(130, 0));
    if (!saveEnabled)
        ImGui::EndDisabled();
    if (!saveEnabled && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", ConflictMarkersLeftText());
    }
    // Ctrl+Enter saves under the same rule as the button: not while a conflict marker is left. Neither the
    // key nor the button does anything once Use Mine or Use Theirs was picked earlier in this frame.
    const bool stillOpen = !g_conflictResolveRun.InProgress();
    const bool keyboardSave = keys.Save && stillOpen;
    if ((saveClicked || keyboardSave) && saveEnabled && stillOpen) {
        doResolve(std::string(d.conflictResolveBuf.data()), keyboardSave);
    }
    if (keyboardSave && !saveEnabled) {
        g_conflictFocusFieldPending = true; // turned down: the caret goes back into the text to fix it
    }
    ImGui::SameLine();
    // Takes the marker lines out and keeps everything else, a half-done merge included. It does not save: the user
    // still orders and trims the two versions.
    if (ImGui::Button(SmatchetLocalization::T("offline.conflict.keep_both", "Keep both")) &&
        !g_conflictResolveRun.InProgress()) {
        SetConflictText(
            d, TextMerge::WithoutConflictMarkers(std::string(d.conflictResolveBuf.data()), cc.Mine, cc.Theirs));
        g_conflictFocusFieldPending = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(80, 0)) || keys.Close) {
        CancelConflictModal(d);
    }
    DrawConflictKeysHint("offline.conflict.keys_text",
                         "Ctrl+Enter saves. Esc leaves the text box and keeps what you typed.");
}

// What kind of value the queued edit's field takes, for the hint under the resolved-value box and for the text
// shown when the replay turns the value down (#115). The kind comes from the conflict context: the kind the queue
// service recorded, else the field id (a Jira sprint is a custom field whose id does not say so, #2513).
enum class ScalarConflictKind : unsigned char { Estimate, Sprint, Other };

static ScalarConflictKind ScalarKindForField(const std::string& fieldId, const std::string& fieldKind) {
    if (TrackerFieldValueUtils::IsTimeDurationField(fieldId)) {
        return ScalarConflictKind::Estimate;
    }
    if (fieldKind == "sprint") {
        return ScalarConflictKind::Sprint;
    }
    return ToLowerAsciiCopy(fieldId).find("sprint") != std::string::npos ? ScalarConflictKind::Sprint
                                                                         : ScalarConflictKind::Other;
}

static TrackerParseExplain::ParseMessageId RejectionIdForKind(ScalarConflictKind kind) {
    switch (kind) {
    case ScalarConflictKind::Estimate:
        return TrackerParseExplain::ParseMessageId::ConflictValueRejectedEstimate;
    case ScalarConflictKind::Sprint:
        return TrackerParseExplain::ParseMessageId::ConflictValueRejectedSprint;
    case ScalarConflictKind::Other:
    default:
        return TrackerParseExplain::ParseMessageId::ConflictValueRejectedGeneric;
    }
}

// Why a chosen value was refused. Its options come from an open view of the edit's own tracker site, so without one
// there is nothing to match it with; an estimate needs no options.
static std::string ScalarRefusalText(const UiDrawSession& d, const AppController& app, ScalarConflictKind kind) {
    std::string reason;
    if (kind != ScalarConflictKind::Estimate && !d.conflictBackendKey.empty() &&
        !app.HasOpenViewOf(d.conflictBackendKey)) {
        reason = SmatchetLocalization::T(
            "offline.conflict.other_site",
            "This edit belongs to another tracker site. Open a view of that site, then resolve it again.");
    } else {
        TrackerParseExplain::ParseMessage rejected;
        rejected.Id = RejectionIdForKind(kind);
        reason = TrackerParseExplain::DescribeParseMessage(rejected);
    }
    return reason + " " +
           SmatchetLocalization::T("offline.conflict.kept_edit",
                                   "The edit is still waiting and your resolution is still here.");
}

static const char* ScalarHintForKind(ScalarConflictKind kind) {
    switch (kind) {
    case ScalarConflictKind::Estimate:
        return SmatchetLocalization::T("offline.conflict.hint.estimate", "An estimate takes a time like 3d or 2h 30m.");
    case ScalarConflictKind::Sprint:
        return SmatchetLocalization::T("offline.conflict.hint.sprint", "A sprint takes its name or its id.");
    case ScalarConflictKind::Other:
    default:
        return SmatchetLocalization::T("offline.conflict.hint.other", "Enter one of this field's own values.");
    }
}

// The value as it will be sent: an estimate is read the tolerant way ("1.5d", "90 m") and sent as "1d 4h" / "1h 30m".
// `problem` is set when an estimate does not read, and Save value stays off until it does.
static std::string ResolvedValueToSend(const std::string& typed, ScalarConflictKind kind,
                                       TrackerParseExplain::ParseMessage& problem) {
    problem = TrackerParseExplain::ParseMessage();
    if (kind != ScalarConflictKind::Estimate) {
        return typed;
    }
    const TrackerParseExplain::DurationParse parsed =
        TrackerParseExplain::ParseDurationInput(typed, TrackerParseExplain::BareNumberUnit::Minutes);
    if (parsed.Ok) {
        return parsed.Canonical;
    }
    problem =
        parsed.Empty
            ? TrackerParseExplain::ParseMessage{TrackerParseExplain::ParseMessageId::ConflictValueRejectedEstimate,
                                                std::string(), 0, 0}
            : parsed.Message;
    return typed;
}

// Scalar conflict pane (`kind:"scalar"`): mine vs theirs + an editable value. Use Mine / Use
// Theirs / Save edited. Use Mine, and Save with nothing typed, re-queue the edit exactly as it was queued. Any other
// choice writes the chosen value as it is (no Markdown reconversion); an estimate is sent in its
// canonical form ("1h 30m"), read the tolerant way first.
static void DrawConflictPaneScalar(OfflineDrawCtx& octx, const ConflictModalCtx& cc) {
    AppController& app = octx.app;
    UiDrawSession& d = octx.d;
    const ConflictModalKeys keys = ReadConflictModalKeys(d, "##SCResolved");

    const ImVec2 vp = ImGui::GetMainViewport()->Size;
    const float halfW = vp.x * 0.28f;

    ImGui::TextDisabled("Offline edit conflict — the server value changed since you edited this field.");
    ImGui::Spacing();

    ImGui::BeginGroup();
    ImGui::Text("Your value (mine)");
    if (cc.MineKnown) {
        ImGui::InputText("##SCMine", const_cast<char*>(cc.Mine.c_str()), cc.Mine.size() + 1,
                         ImGuiInputTextFlags_ReadOnly);
    } else {
        ImGui::TextDisabled("%s", SmatchetLocalization::T("offline.conflict.mine_unknown",
                                                          "This value cannot be shown. Use Mine sends it as queued."));
    }
    ImGui::EndGroup();
    ImGui::SameLine(0.0f, halfW * 0.05f);
    ImGui::BeginGroup();
    ImGui::Text("Server value (theirs)");
    ImGui::InputText("##SCTheirs", const_cast<char*>(cc.Theirs.c_str()), cc.Theirs.size() + 1,
                     ImGuiInputTextFlags_ReadOnly);
    ImGui::EndGroup();

    ImGui::Spacing();
    ImGui::Text("Resolved value (edit, or pick a side below):");
    if (d.conflictResolveBuf.empty()) {
        SetConflictText(d, std::string());
    }
    TakeConflictCaretRequest();
    ImGui::SetNextItemWidth(-FLT_MIN);
    // The value is selected whenever the caret enters, by key or by click, so typing replaces it. An arrow
    // key or a second click places the caret and keeps it.
    const bool enterSaves = ImGui::InputText("##SCResolved", d.conflictResolveBuf.data(), d.conflictResolveBuf.size(),
                                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (ImGui::IsItemEdited()) {
        ForgetConflictCancelWarning(d);
    }
    ImGui::Spacing();

    // The kind of value this field takes: a hint while it reads, the parser's reason while it does not (#115).
    const ScalarConflictKind kind = ScalarKindForField(cc.FieldId, cc.FieldKind);
    TrackerParseExplain::ParseMessage valueProblem;
    const std::string valueToSend = ResolvedValueToSend(std::string(d.conflictResolveBuf.data()), kind, valueProblem);
    if (valueProblem.IsError()) {
        smatchet::ui::DrawInlineParseError(valueProblem);
    } else {
        ImGui::TextDisabled("%s", ScalarHintForKind(kind));
    }

    auto useMine = [&](bool byKey) { KeepMyQueuedEdit(app, d, byKey); };
    auto doResolve = [&](const std::string& chosen, bool byKey) {
        StartConflictResolve(app, d, MakeResolution("scalar", chosen), kConflictRequeued,
                             ScalarRefusalText(d, app, kind), byKey);
    };

    const bool nothingTyped = g_conflictSeed == d.conflictResolveBuf.data();
    DrawConflictPickButtons(keys, [&] { useMine(false); }, [&] { doResolve(cc.Theirs, false); });
    ImGui::SameLine();
    // Neither a key nor the button does anything once Use Mine or Use Theirs was picked earlier in this frame.
    const bool stillOpen = !g_conflictResolveRun.InProgress();
    // The field opens empty when the queued value cannot be shown: an Enter there must not clear the field.
    const bool nothingToSave = !cc.MineKnown && nothingTyped;
    const bool saveBlocked = valueProblem.IsError() || nothingToSave;
    const bool keyboardSave = (enterSaves || keys.Save) && stillOpen && !saveBlocked;
    if (saveBlocked) {
        ImGui::BeginDisabled();
    }
    const bool saveClicked =
        smatchet::ui::KeyHintButton("Save value", smatchet::ui::CtrlEnterKeyName(), ImVec2(130, 0));
    if (saveBlocked) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", nothingToSave ? SmatchetLocalization::T("offline.conflict.type_or_pick",
                                                                            "Type a value, or pick a side.")
                                                  : TrackerParseExplain::DescribeParseMessage(valueProblem).c_str());
        }
    }
    if ((saveClicked || keyboardSave) && stillOpen) {
        if (nothingTyped) {
            useMine(keyboardSave);
        } else {
            doResolve(valueToSend, keyboardSave);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(80, 0)) || keys.Close) {
        CancelConflictModal(d);
    }
    DrawConflictKeysHint("offline.conflict.keys_scalar", "Enter saves. Esc leaves the field and keeps what you typed.");
}

// Unverified pane for the `unverified` kind, where the server value could not be read. The
// Force Mine button replays the queued edit (an Original Estimate edit sends only that estimate); the Discard
// button deletes the queue row behind an Undo toast (DiscardConflictEditWithUndo).
static void DrawConflictPaneUnverified(OfflineDrawCtx& octx, const ConflictModalCtx& cc) {
    AppController& app = octx.app;
    UiDrawSession& d = octx.d;
    const ConflictModalKeys keys = ReadConflictModalKeys(d, nullptr);

    ImGui::TextDisabled("The server value for this field couldn't be read, so we can't tell whether it changed.");
    ImGui::Spacing();
    ImGui::Text("Your value (mine)");
    ImGui::InputText("##UVMine", const_cast<char*>(cc.Mine.c_str()), cc.Mine.size() + 1, ImGuiInputTextFlags_ReadOnly);
    ImGui::Spacing();

    if (ImGui::Button("Force Mine", ImVec2(130, 0))) {
        // Replay the queued edit (no value change) and clear the conflict.
        StartConflictResolve(app, d, MakeResolution("unverified", cc.Mine), "Forcing your edit — re-queued for replay.",
                             kConflictNotRequeued, false);
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard my edit", ImVec2(150, 0))) {
        DiscardConflictEditWithUndo(app, d);
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(80, 0)) || keys.Close) {
        CancelConflictModal(d);
    }
}

// Non-actionable pane for a malformed / unknown conflict_context_json (Valid==false). Renders a
// read-only explanation and offers ONLY Close + Discard (undoable) — never Use Mine/Theirs/Force/Save,
// which on a corrupt context could resolve the row to empty content and clobber the user's edit.
static void DrawConflictPaneUnknown(OfflineDrawCtx& octx) {
    UiDrawSession& d = octx.d;
    AppController& app = octx.app;
    const ConflictModalKeys keys = ReadConflictModalKeys(d, nullptr);

    ImGui::TextDisabled("Conflict details could not be read.");
    ImGui::Spacing();
    ImGui::TextUnformatted("Close keeps the edit queued; Discard drops it.");
    ImGui::SameLine();
    SmatchetHelpMarker::Render("offline.conflict_unknown.help",
                               "This offline edit's conflict details could not be read (corrupt or stale data). "
                               "To avoid overwriting either version with empty content, this conflict can't be "
                               "resolved automatically. Close to leave the edit queued, or discard it to drop the "
                               "queued change.");
    ImGui::Spacing();

    if (ImGui::Button("Discard my edit", ImVec2(150, 0))) {
        DiscardConflictEditWithUndo(app, d);
    }
    ImGui::SameLine();
    if (ImGui::Button("Close", ImVec2(80, 0)) || keys.Close) {
        CancelConflictModal(d);
    }
}

static void DrawOfflineConflictModal(OfflineDrawCtx& octx) {
    UiDrawSession& d = octx.d;

    // Merge-conflict resolution modal (PR-F / ADR-0016)
    if (d.showConflictResolveModal) {
        // Open + size the popup once per trigger.
        ImGui::OpenPopup("ResolveMergeConflict");
        d.showConflictResolveModal = false;
        d.conflictResolveError.clear();

        // Seed the resolved buffer from the conflict context on open. Rich `text` seeds the
        // conflict-marker template; scalar seeds the editable value with "mine".
        const ConflictModalCtx seedCtx = ParseConflictModalCtx(d.conflictContextJson);
        if (!seedCtx.Valid) {
            // Malformed / unknown kind → non-actionable pane; no editable buffer to seed.
            ReleaseConflictText(d);
        } else if (seedCtx.Kind == "scalar") {
            SetConflictText(d, seedCtx.Mine);
        } else if (seedCtx.Kind == "unverified") {
            ReleaseConflictText(d);
        } else {
            SetConflictText(d, "<<<<<<< mine\n" + seedCtx.Mine + "\n=======\n" + seedCtx.Theirs + "\n>>>>>>> theirs");
        }
        // Keyboard: the caret starts in the resolved field (the panes without one have nothing to type in),
        // and what the field holds now is the baseline for "nothing typed".
        g_conflictSeed.assign(d.conflictResolveBuf.empty() ? "" : d.conflictResolveBuf.data());
        g_conflictFocusFieldPending = !d.conflictResolveBuf.empty();
        g_conflictDialog = smatchet::ui::DialogScopeState();
        g_conflictEscUnsavedHint = false;
        // A resolution typed here before and cancelled comes back. The baseline stays the seed, so the
        // restored text counts as typed: Esc does not close around it.
        RestoreConflictDraft(d, seedCtx);
    }

    const bool wasOpen = g_conflictPopupWasOpen;
    if (smatchet::ui::BeginDialog(g_conflictDialog, "ResolveMergeConflict", nullptr,
                                  ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        const ConflictModalCtx cc = ParseConflictModalCtx(d.conflictContextJson);
        const bool resolving = g_conflictResolveRun.InProgress(); // as the frame began: the pane can start one
        ImGui::BeginDisabled(resolving);
        if (!cc.Valid) {
            DrawConflictPaneUnknown(octx);
        } else if (cc.Kind == "scalar") {
            DrawConflictPaneScalar(octx, cc);
        } else if (cc.Kind == "unverified") {
            DrawConflictPaneUnverified(octx, cc);
        } else {
            DrawConflictPaneText(octx, cc);
        }
        ImGui::EndDisabled();
        if (resolving) {
            ImGui::TextDisabled("%s", SmatchetLocalization::T("offline.conflict.working", "Working..."));
        }
        ShowConflictResolveAnswer(d, true);
        if (!d.conflictResolveError.empty()) {
            ImGui::TextWrapped("%s", d.conflictResolveError.c_str());
        }
        if (g_conflictDraftRestored && !g_conflictResolveRun.InProgress()) {
            if (ImGui::Button(SmatchetLocalization::T("offline.conflict.start_over", "Start over"))) {
                DropConflictDraft(d);
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s", SmatchetLocalization::T("offline.conflict.draft_restored",
                                                              "This is what you typed here before you cancelled."));
        }
        if (g_conflictEscUnsavedHint) {
            ImGui::TextWrapped("%s", ConflictEscUnsavedHintText());
        }
        smatchet::ui::EndDialog(g_conflictDialog);
        g_conflictPopupWasOpen = true;
        return;
    }
    // Not drawn: closed, or open but skipped this frame (a minimized viewport), which is not a close.
    const bool openNow = ConflictResolverPopupOpen();
    g_conflictPopupWasOpen = openNow;
    if (!d.conflictResolveBuf.empty()) {
        if (d.conflictResolveDbId == 0) {
            ReleaseConflictText(d);
        } else if (wasOpen && !openNow) {
            // Closed by neither Cancel nor a resolve (both empty the field): another window took the focus.
            // FocusWindow / SetWindowFocus close every popup above that window (MCP pane.focus, a click the
            // test engine aims through a toast). Keep what was typed, as Cancel does, once, on the frame after
            // the close.
            KeepTypedAndResetConflict(d);
        }
    }
    if (!openNow) { // after the block above: a resolution that was accepted takes its kept text with it
        ShowConflictResolveAnswer(d, false);
    }
}

} // namespace

bool SmatchetOfflineConflictUnsavedHintShownForTest() { return g_conflictEscUnsavedHint; }

const char* SmatchetOfflineConflictUnsavedHintTextForTest() { return ConflictEscUnsavedHintText(); }

bool SmatchetOfflineConflictDraftRestoredForTest() { return g_conflictDraftRestored; }

void SmatchetOfflineConflictDraftsClearForTest() {
    smatchet::drafts::EraseSurface(kConflictDraftSurface);
    g_conflictDraftRestored = false;
}

bool SmatchetOfflineConflictResolvingForTest() { return g_conflictResolveRun.InProgress(); }

int SmatchetOfflineConflictDiscardHeldCountForTest() { return static_cast<int>(g_conflictDiscardHeld.size()); }

bool SmatchetOfflineConflictDiscardHeldForTest(std::int64_t id) { return g_conflictDiscardHeld.count(id) != 0; }

// P2-M1 confirm modal: opened from RequestOfflineDiscard when the discard set contains
// rows still queued to replay. Panel-level (outside the row context popup) so the modal
// survives the context menu closing on the click.
static void DrawOfflineDiscardConfirmModal(OfflineDrawCtx& ctx) {
    if (g_offlineDiscardConfirmRequested) {
        ImGui::OpenPopup("Discard queued work?###OfflineDiscardConfirm");
        g_offlineDiscardConfirmRequested = false;
    }
    // Keys: smatchet::ui::ConfirmFooter. Destructive, so Keep takes the keyboard on open and Enter keeps.
    static smatchet::ui::DialogScopeState s_discardDialog;
    if (!smatchet::ui::BeginDialog(s_discardDialog, "Discard queued work?###OfflineDiscardConfirm", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ImGui::TextWrapped("%s", SmatchetLocalization::Format(
                                 "offline.discard_confirm",
                                 "%d row(s) are still queued to replay to the tracker - they are the only copy "
                                 "of that offline work. Discard deletes them permanently.",
                                 static_cast<int>(g_offlineDiscardConfirmKeys.size())));
    ImGui::Spacing();
    const smatchet::dialogkeys::ConfirmPick pick =
        smatchet::ui::ConfirmFooter(s_discardDialog, smatchet::ui::DestructiveFooter("Discard rows", "Keep"));
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        DiscardOfflineRowKeys(ctx, g_offlineDiscardConfirmKeys);
        g_offlineDiscardConfirmKeys.clear();
        ImGui::CloseCurrentPopup();
    } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
        g_offlineDiscardConfirmKeys.clear();
    }
    smatchet::ui::EndDialog(s_discardDialog);
}

bool DrawUnifiedOfflineQueuesPanel(AppController& app, UiDrawSession& d) {
    // The queues as last published by a worker: the panel never reads SQLite in a frame (Pillar 2).
    const std::shared_ptr<const OfflineQueueSnapshot> queues = app.GetOfflineQueueSnapshot();
    const bool queuesEmpty = queues->PendingCreates.empty() && queues->DeadCreates.empty() &&
                             queues->PendingEdits.empty() && queues->DeadEdits.empty();
    std::vector<UnifiedOfflineRow> rows =
        BuildUnifiedOfflineRows(queues->PendingCreates, queues->DeadCreates, queues->PendingEdits, queues->DeadEdits);
    // Before the empty-queue return: a discard that deleted the last queued row is forgotten here.
    DropHeldConflictDiscards(app, d, rows);
    if (queuesEmpty && !SmatchetOfflineQueueActionsUi::HasRows(app)) {
        return false;
    }
    PruneOfflineSelectionToLiveRows(rows);
    ExpireOfflinePanelStatus(d);

    OfflineDrawCtx ctx{app, d, rows, std::string(), app.LiveCacheBackendKeys()};

    ImGui::PushID("unifiedOfflineQueues");
    DrawOfflineQueueHeader(ctx);
    DrawOfflineQueueToolbar(ctx);
    if (!rows.empty()) {
        DrawOfflineQueueTable(ctx);
    }
    SmatchetOfflineQueueActionsUi::Draw(app); // comments and other queued actions (pending_actions)
    HandleOfflineCopyShortcut(ctx);
    ImGui::PopID();

    DrawOfflineConflictModal(ctx);
    DrawOfflineDiscardConfirmModal(ctx);
    return true;
}
