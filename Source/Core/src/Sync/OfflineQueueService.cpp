#include "OfflineQueueService.h"
#include "AttachmentCachePure.h"

#include "BackendAuditTrail.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/TunableLimits.h"
#include "ConfigManager.h"
#include "FieldEditAuditSource.h"
#include "FieldRereadViewPure.h"
#include "IOfflineQueueDeps.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "ITrackerIssueMutations.h"
#include "ITrackerIssueReader.h"
#include "ISyncCache.h"
#include "Json/BoundedJsonParse.h"
#include "LaunchClaim.h"
#include "Logger.h"
#include "Sync/CacheRecreatingMessage.h"
#include "Types/BoardFieldId.h"
#include "Sync/PendingActionQueueService.h"
#include "Sync/QueuedRowDiscards.h"
#include "Sync/ReplayPassLaunch.h"
#include "SmatchetLocalization.h"
#include "MarkdownConvert.h"
#include "OfflineFieldConflictPolicy.h"
#include "OfflineQueueReplayPolicy.h"
#include "PendingActionPolicyPure.h"
#include "ScopeExit.h"
#include "StringUtil.h"
#include "TextMerge.h"
#include "Tracker/QueuedDraftHoldPure.h"
#include "Tracker/TrackerFieldDisplayTextPure.h"
#include "TrackerFieldPayloadPure.h" // sprint_add + timetracking queued payloads
#include "UiThreadAffinity.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// True while no queued write for `backendKey` may be sent: the user made the app read-only, or its tracker's stored
// token is withheld (a refusal would archive the row).
bool IsReplayPaused(const std::string& backendKey) {
    const TrackerConfig cfg = ConfigManager::Load();
    return cfg.ReadOnlyMode || smatchet::cache_keys::WaitsForWithheldToken(cfg, backendKey);
}

using smatchet::ScopeExit;
using smatchet::sync::LaunchReplayPass;
using smatchet::sync::ReplaySchedule;
using ReplayPass = ReplaySchedule::Pass;
using smatchet::sync::ReplayGate;

// How soon a failed first read of the queues (no view published yet) is retried.
constexpr std::chrono::seconds kSnapshotLoadRetryAfter{5};

// True when `rows` holds a row queued under `backendKey` that `replayable` accepts. Pure, decided from
// the published view, so a tick costs no SQLite while nothing is queued for this pane.
template <typename RowT, typename Pred>
bool HasReplayableRow(const std::vector<RowT>& rows, const std::string& backendKey, Pred replayable) {
    return !backendKey.empty() && std::any_of(rows.begin(), rows.end(), [&](const RowT& row) {
        return row.BackendKey == backendKey && replayable(row);
    });
}

// Anonymous-namespace helpers (formerly in AppController_IssueCreateOffline.cpp). Used by the
// Tick* replay loops below to format dead-letter audit lines.
std::string SanitizeOfflineQueueDetail(std::string s) {
    for (char& c : s) {
        if (c == '\n' || c == '\r' || c == '\t') {
            c = ' ';
        }
        if (c == '=') {
            c = ':';
        }
    }
    return s;
}

// Build the AUDIT-TRAIL copy of a queued draft: parse the serialized payload back into a
// structured JSON object and run it through the audit trail's key-name redactor while the
// nested `fields` are still real JSON keys. A flat serialized string would slip the sensitive
// nested keys past the redactor (security #10). RedactJson is idempotent, so AppendEvent's own
// redaction pass leaves this already-redacted object unchanged. On the (not-expected) parse
// failure we emit a placeholder rather than the raw string, so we never leak an unredacted draft.
nlohmann::json MakeAuditDraft(const std::string& payload) {
    std::string parseErr;
    nlohmann::json parsed = smatchet::json_safe::ParseBounded(payload, parseErr);
    if (!parseErr.empty()) {
        return nlohmann::json{{"redaction_error", "draft payload not parseable for audit redaction"}};
    }
    return BackendAuditTrail::RedactJson(parsed);
}

std::string FormatOfflineQueueTerminalLine(const char* action, const char* stage, const char* reason,
                                           std::string detail) {
    detail = SanitizeOfflineQueueDetail(std::move(detail));
    std::string out;
    out.reserve(64u + detail.size());
    out += "action=";
    out += action;
    out += " stage=";
    out += stage;
    out += " reason=";
    out += reason;
    out += " detail=";
    out += detail;
    return out;
}

// Skip leading ASCII whitespace, returning the index of the first non-space char (or size()).
size_t FirstNonWhitespace(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
        ++i;
    return i;
}

// Multi-grid Slice 1c replay-matching rule (ADR-0018 decision 4): a context's replay tick
// processes ONLY rows whose `backend_key` strictly equals the replaying context's key. Rows
// whose backend has no live context simply stay queued — never replayed against a wrong
// backend, never dropped. Post-stamp an empty key cannot occur; if encountered (corrupt or
// hand-edited DB) treat as no-match + WARN. `RowT` is PendingCreate / PendingFieldEditRecord
// (both carry `Id` + `BackendKey`).
template <typename RowT>
void FilterRowsToReplayBackendKey(std::vector<RowT>& rows, const std::string& replayBackendKey, const char* tickName) {
    if (replayBackendKey.empty()) {
        // Tick fired before the backend resolved its cache key (CR-951-2). Stay-queued is the
        // safe outcome — but make the skip visible (once per tick, not per row) instead of
        // silently dropping every keyed row from the replay set.
        if (!rows.empty()) {
            LOG_WARN("OfflineQueueService::%s: replay backend key is empty (tick before backend init?) — "
                     "%zu queued row(s) skipped this pass, left queued",
                     tickName, rows.size());
        }
        rows.clear();
        return;
    }
    std::vector<RowT> matched;
    matched.reserve(rows.size());
    for (auto& row : rows) {
        if (row.BackendKey == replayBackendKey) {
            matched.push_back(std::move(row));
        } else if (row.BackendKey.empty()) {
            LOG_WARN("OfflineQueueService::%s: row id=%lld has empty backend_key (corrupt/hand-edited DB) — "
                     "treated as no-match, left queued",
                     tickName, static_cast<long long>(row.Id));
        }
    }
    rows.swap(matched);
}

// The payload a Force Mine ("unverified") resolution stores, in `out`: the queued payload as is, except that an
// Original Estimate edit loses its copy of the remaining estimate, which could not be re-read, so it replays
// alone without another re-fetch (see TrackerFieldPayloadPure.h for why only that estimate may be sent alone).
// A Remaining Estimate edit keeps its copy: it still re-reads the original before sending, so it waits for the
// issue to be readable again. False when an Original Estimate payload holds no usable edited estimate: forcing
// it would send nothing of the user's (only a stale copy, or an empty update), so the edit stays suspended and
// the user can discard it. Any other payload is kept verbatim.
bool ForceMinePayload(const PendingFieldEditRecord& row, std::string& out) {
    out = row.FieldsPayloadJson;
    if (!TrackerFieldPayloadPure::EstimateEditCanBeSentAlone(row.FieldId)) {
        return true;
    }
    std::string parseErr;
    nlohmann::json payload = smatchet::json_safe::ParseBounded(row.FieldsPayloadJson, parseErr);
    if (!parseErr.empty() || !TrackerFieldPayloadPure::IsTimetrackingPayload(payload)) {
        return true;
    }
    if (!TrackerFieldPayloadPure::DropUntouchedEstimate(row.FieldId, payload)) {
        return false;
    }
    out = payload.dump();
    return true;
}

// "Use Mine" on a scalar conflict replays the queued payload byte for byte. The copy of the estimate the user did
// not edit stays in: the server was readable, and the replay re-reads that estimate before it sends. False when
// the stored payload holds no edit to send.
bool ScalarMinePayload(const PendingFieldEditRecord& row, std::string& out) {
    std::string parseErr;
    nlohmann::json payload = smatchet::json_safe::ParseBounded(row.FieldsPayloadJson, parseErr);
    if (!parseErr.empty() || !payload.is_object() || payload.empty()) {
        return false;
    }
    if (TrackerFieldPayloadPure::IsTimetrackingPayload(payload) &&
        !TrackerFieldPayloadPure::DropUntouchedEstimate(row.FieldId, payload)) {
        return false;
    }
    out = row.FieldsPayloadJson;
    return true;
}

// Plane and Linear take only record ids for a status, label, user or cycle; Jira and GitHub also take some names.
tracker_field_text::ChoiceRef ChoiceRefFor(const std::string& backendKey) {
    const std::string kind = smatchet::cache_keys::CacheBackendKeyKind(backendKey);
    return kind == "Plane" || kind == "Linear" ? tracker_field_text::ChoiceRef::IdOnly
                                               : tracker_field_text::ChoiceRef::NameAllowed;
}
} // namespace

namespace OfflineFieldEditMergeDetail {
// Pure rich-content -> markdown helpers, factored out of the 3-way merge path so they are
// unit-testable in isolation and keep `ResolveFieldEditThreeWayMerge` under the branch cap.

bool DetectRichKindIsAdf(const std::string& rich) {
    const size_t i = FirstNonWhitespace(rich);
    return i < rich.size() && rich[i] == '{';
}

std::string RichToMarkdown(const std::string& rich) {
    if (rich.empty())
        return rich;
    const size_t i = FirstNonWhitespace(rich);
    if (i < rich.size() && rich[i] == '{') {
        try {
            std::string parseErr;
            auto j = smatchet::json_safe::ParseBounded(rich, parseErr);
            if (parseErr.empty() && j.is_object() && j.value("type", std::string()) == "doc")
                return MarkdownConvert::AdfToMarkdown(j);
        } catch (...) {
            // catch-all-ok: malformed/partial rich JSON falls through to return the
            // raw string verbatim below — a non-throwing deterministic fallback for
            // untrusted queued payloads (mirrors the pre-refactor merge-path catch).
        }
    }
    if (i < rich.size() && rich[i] == '<') {
        bool fell = false;
        return MarkdownConvert::HtmlSubsetToMarkdown(rich, &fell);
    }
    return rich;
}

static bool IsAdfDocument(const nlohmann::json& value) {
    const auto type = value.is_object() ? value.find("type") : value.end();
    return value.is_object() && type != value.end() && *type == "doc";
}

// Convert the queued "mine" payload value (ADF doc object or HTML/markdown string) to markdown.
std::string MineValueToMarkdown(const nlohmann::json& myVal) {
    if (IsAdfDocument(myVal)) {
        return MarkdownConvert::AdfToMarkdown(myVal);
    }
    if (myVal.is_string()) {
        bool fell = false;
        std::string mineMd = MarkdownConvert::HtmlSubsetToMarkdown(myVal.get<std::string>(), &fell);
        if (fell)
            mineMd = RichToMarkdown(myVal.get<std::string>());
        return mineMd;
    }
    return std::string();
}
} // namespace OfflineFieldEditMergeDetail

namespace {

// The payload value of a text the user resolved in Markdown. `richKind` is what the tracker stores.
nlohmann::json RichTextPayloadValue(const std::string& richKind, const std::string& markdown) {
    if (richKind == "adf") {
        return MarkdownConvert::MarkdownToAdf(markdown);
    }
    return richKind == "markdown" ? nlohmann::json(markdown)
                                  : nlohmann::json(MarkdownConvert::MarkdownToHtml(markdown));
}

// A long text without a rich base: the tracker stores plain Markdown (Linear), or its value was blank (Jira, Plane).
// Turns the scalar conflict in `ctx` into a `text` one, whose dialog holds a long text and keeps its formatting.
void DescribeLongTextConflict(const nlohmann::json& fieldsPayload, const CachedTicket& fresh, nlohmann::json& ctx) {
    const std::string fieldId = ctx["fieldId"].get<std::string>();
    const char* richKind = nullptr;
    auto queued = fieldsPayload.find(fieldId);
    if (queued == fieldsPayload.end()) {
        queued = fieldsPayload.find(fieldId + "_html");
        richKind = "html";
    } else if (OfflineFieldEditMergeDetail::IsAdfDocument(*queued)) {
        richKind = "adf";
    } else if (fieldId == "description" && queued->is_string()) {
        richKind = "markdown";
    }
    if (queued == fieldsPayload.end() || richKind == nullptr) {
        return;
    }
    ctx["kind"] = "text";
    ctx["richKind"] = richKind;
    ctx["mine"] = std::string(richKind) == "markdown" ? queued->get<std::string>()
                                                      : OfflineFieldEditMergeDetail::MineValueToMarkdown(*queued);
    const std::string theirsRich = fresh.GetFieldRichValue(fieldId);
    if (!theirsRich.empty()) {
        ctx["theirs"] = OfflineFieldEditMergeDetail::RichToMarkdown(theirsRich);
    }
}

void DropRowsStillInMemory(const smatchet::sync::HeldFieldEditRows& held, const ISyncCache& cache,
                           std::vector<PendingFieldEditRecord>& rows) {
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [&](const PendingFieldEditRecord& row) { return held.IsHeld(cache, row.Id); }),
               rows.end());
}

// Whether both texts list the same values of a field that takes several: the tracker may give them back in another
// order. The tracker's text can have any length, so a very long one is only compared as it stands, by the caller.
bool SameListInAnyOrder(const nlohmann::json& fieldsPayload, const std::string& fieldId, const std::string& a,
                        const std::string& b) {
    constexpr std::size_t kLongestList = 64 * 1024;
    const auto queued = fieldsPayload.find(fieldId);
    if (queued == fieldsPayload.end() || !queued->is_array() || a.size() > kLongestList || b.size() > kLongestList) {
        return false;
    }
    const auto sorted = [](const std::string& joined) {
        std::vector<std::string> values = SplitAndTrim(joined);
        std::sort(values.begin(), values.end());
        return values;
    };
    return sorted(a) == sorted(b);
}

// Whether the tracker's formatted text is the queued one, both read as Markdown.
bool SameFormattedText(const nlohmann::json& fieldsPayload, const std::string& fieldId, const CachedTicket& fresh) {
    const std::string theirsRich = fresh.GetFieldRichValue(fieldId);
    auto queued = fieldsPayload.find(fieldId);
    if (queued == fieldsPayload.end()) {
        queued = fieldsPayload.find(fieldId + "_html");
    }
    return !theirsRich.empty() && queued != fieldsPayload.end() &&
           OfflineFieldConflictPolicy::SameFieldValue(OfflineFieldEditMergeDetail::MineValueToMarkdown(*queued),
                                                      OfflineFieldEditMergeDetail::RichToMarkdown(theirsRich));
}

} // namespace

OfflineQueueService::OfflineQueueService(IOfflineQueueDeps& deps)
    : deps_(deps), snapshot_("OfflineQueueService", deps, [this, &deps](ISyncCache& cache, OfflineQueueSnapshot& next) {
          DeleteSettledFieldEditRows(cache);
          next.PendingCreates = cache.LoadPendingCreates();
          next.DeadCreates = cache.LoadDeadPendingCreates();
          next.PendingEdits = cache.LoadPendingFieldEdits();
          next.DeadEdits = cache.LoadDeadPendingFieldEdits();
          if (const smatchet::sync::QueuedRowDiscards* const discards = deps.QueuedDiscards()) {
              discards->DropHeldRows(SyncQueue::Creates, next.PendingCreates, next.DeadCreates);
              discards->DropHeldRows(SyncQueue::FieldEdits, next.PendingEdits, next.DeadEdits);
          }
          DropRowsStillInMemory(heldFieldEdits_, cache, next.PendingEdits);
      }) {}

std::shared_ptr<const OfflineQueueSnapshot> OfflineQueueService::Snapshot() const { return snapshot_.Get(); }

void OfflineQueueService::RequestSnapshotRefresh() { snapshot_.Invalidate(); }

void OfflineQueueService::PublishSnapshot(ISyncCache& cache) { snapshot_.Publish(cache); }

void OfflineQueueService::RefreshSnapshotAsync(bool force) { snapshot_.RequestAsync(force, kSnapshotLoadRetryAfter); }

bool OfflineQueueService::EnsureSnapshotLoaded() {
    if (!snapshot_.Loaded() && deps_.CacheShared()) {
        RefreshSnapshotAsync(false);
    }
    return snapshot_.Loaded();
}

std::size_t OfflineQueueService::GetPendingCreateCount() const {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return 0;
    }
    try {
        return cache->LoadPendingCreates().size();
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::GetPendingCreateCount failed: %s", ex.what());
        return 0;
    } catch (...) {
        LOG_ERROR("OfflineQueueService::GetPendingCreateCount failed: unknown exception");
        return 0;
    }
}

std::size_t OfflineQueueService::GetDeadPendingCreateCount() const {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return 0;
    }
    try {
        return cache->GetDeadPendingCreateCount();
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::GetDeadPendingCreateCount failed: %s", ex.what());
        return 0;
    } catch (...) {
        LOG_ERROR("OfflineQueueService::GetDeadPendingCreateCount failed: unknown exception");
        return 0;
    }
}

std::vector<PendingCreate> OfflineQueueService::GetPendingCreates() const {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return {};
    }
    try {
        return cache->LoadPendingCreates();
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::GetPendingCreates failed: %s", ex.what());
        return {};
    } catch (...) {
        LOG_ERROR("OfflineQueueService::GetPendingCreates failed: unknown exception");
        return {};
    }
}

std::vector<DeadPendingCreate> OfflineQueueService::GetDeadPendingCreates() const {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return {};
    }
    try {
        std::vector<DeadPendingCreate> dead = cache->LoadDeadPendingCreates();
        if (const smatchet::sync::QueuedRowDiscards* const discards = deps_.QueuedDiscards()) {
            std::vector<PendingCreate> live;
            discards->DropHeldRows(SyncQueue::Creates, live, dead);
        }
        return dead;
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::GetDeadPendingCreates failed: %s", ex.what());
        return {};
    } catch (...) {
        LOG_ERROR("OfflineQueueService::GetDeadPendingCreates failed: unknown exception");
        return {};
    }
}

std::string OfflineQueueService::TakeLegacyPendingStartupBanner() { return std::move(legacyPendingStartupBanner_); }

void OfflineQueueService::RunLegacyProjectSweep(const std::string& legacyJiraProjectKey,
                                                const std::string& legacyPlaneProjectId,
                                                const std::string& trackerType) {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        LOG_WARN("OfflineQueueService::RunLegacyProjectSweep skipped: cache not initialized.");
        return;
    }
    const bool backendIsPlane = ConfigManager::NormalizeViewsBackendKey(trackerType) == "Plane";
    if (RunLegacyProjectSweepOn(*cache, trackerType, backendIsPlane ? legacyPlaneProjectId : legacyJiraProjectKey)) {
        RefreshSnapshotAsync(true);
    }
}

bool OfflineQueueService::RunLegacyProjectSweepOn(ISyncCache& cache, const std::string& trackerType,
                                                  const std::string& legacyProjectKey) {
    static const std::string kSweepFlag = "legacy_project_swept_v1";
    try {
        if (cache.HasCacheMetaFlag(kSweepFlag)) {
            return false;
        }
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::RunLegacyProjectSweep flag probe failed: %s", ex.what());
        return false;
    }

    const std::string& legacyForBackend = legacyProjectKey;

    std::vector<PendingCreate> rows;
    try {
        rows = cache.LoadPendingCreates();
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::RunLegacyProjectSweep LoadPendingCreates failed: %s", ex.what());
        return false;
    }

    const FieldEditAuditSource::ScopedOverride attribution(FieldEditAuditSource::kApp); // nobody asked for it
    LegacyProjectSweepTally tally;
    for (const PendingCreate& pc : rows) {
        SweepOneLegacyPendingCreate(cache, pc, legacyForBackend, tally);
    }

    if (tally.Failed == 0) { // otherwise the next start tries those rows again
        try {
            cache.SetCacheMetaFlag(kSweepFlag);
        } catch (const std::exception& ex) {
            LOG_ERROR("OfflineQueueService::RunLegacyProjectSweep flag set failed: %s", ex.what());
        }
    }

    LOG_INFO("Legacy-project sweep (%s): recovered=%d, dead-lettered=%d, untouched=%d, failed=%d", trackerType.c_str(),
             tally.Recovered, tally.DeadLettered, tally.Untouched, tally.Failed);
    return tally.Recovered > 0 || tally.DeadLettered > 0;
}

void OfflineQueueService::SweepOneLegacyPendingCreate(ISyncCache& cache, const PendingCreate& pc,
                                                      const std::string& legacyForBackend,
                                                      LegacyProjectSweepTally& tally) {
    IssueDraft draft;
    std::string parseErr;
    if (!IssueDraftHelpers::FromJson(pc.Payload, draft, parseErr)) {
        // Malformed payloads are handled by the normal replay tick, which archives them.
        // Skip here so we don't double-archive.
        ++tally.Untouched;
        return;
    }
    if (!draft.ProjectKey.empty()) {
        ++tally.Untouched;
        return;
    }
    // Strategy 1: parent key prefix (Jira-style PROJ-123).
    std::string recoveredKey;
    std::string recoverySource;
    if (!draft.ExistingIssueKey.empty()) {
        const std::size_t dashPos = draft.ExistingIssueKey.find('-');
        if (dashPos != std::string::npos && dashPos > 0) {
            recoveredKey = draft.ExistingIssueKey.substr(0, dashPos);
            recoverySource = std::string("parent='") + draft.ExistingIssueKey + "' -> '" + recoveredKey + "'";
        }
    }
    // Strategy 2: legacy global project (per-backend).
    if (recoveredKey.empty() && !legacyForBackend.empty()) {
        recoveredKey = legacyForBackend;
        recoverySource = std::string("legacy='") + legacyForBackend + "'";
    }

    if (!recoveredKey.empty()) {
        draft.ProjectKey = recoveredKey;
        const std::string newPayload = IssueDraftHelpers::ToJson(draft);
        try {
            cache.UpdatePendingCreatePayload(pc.Id, newPayload);
            ++tally.Recovered;
            LOG_INFO("Sweep: pending_create id=%lld project recovered from %s", static_cast<long long>(pc.Id),
                     recoverySource.c_str());
            BackendAuditTrail::AppendResult("offline_legacy_project_sweep", "startup_migration", std::string(),
                                            std::to_string(pc.Id), true, std::string(),
                                            nlohmann::json{{"pending_create_id", pc.Id},
                                                           {"recovery_source", recoverySource},
                                                           {"project", recoveredKey}});
        } catch (const std::exception& ex) {
            LOG_ERROR("Sweep: UpdatePendingCreatePayload failed id=%lld err=%s", static_cast<long long>(pc.Id),
                      ex.what());
            ++tally.Failed;
        }
        return;
    }

    // Strategy 3: dead-letter.
    const std::string terminal = FormatOfflineQueueTerminalLine(
        "offline_legacy_project_sweep", "startup_migration", "legacy_missing_project",
        std::string("IssueDraft has no ProjectKey and no parent/legacy fallback is available."));
    try {
        cache.ArchivePendingCreate(pc.Id, "legacy_missing_project", terminal);
        ++tally.DeadLettered;
        LOG_WARN("Sweep: pending_create id=%lld dead-lettered (legacy_missing_project)", static_cast<long long>(pc.Id));
        BackendAuditTrail::AppendResult(
            "offline_dead_letter", "startup_migration", std::string(), std::to_string(pc.Id), true, std::string(),
            nlohmann::json{{"pending_create_id", pc.Id}, {"reason", "legacy_missing_project"}});
    } catch (const std::exception& ex) {
        // The row stays queued as it is, and the sweep runs again at the next start (#2995).
        LOG_ERROR("Sweep: ArchivePendingCreate failed id=%lld err=%s; the row stays queued",
                  static_cast<long long>(pc.Id), ex.what());
        ++tally.Failed;
    }
}

// --- Phase 1B: write methods + remaining field-edit read accessors ----------------------

std::int64_t OfflineQueueService::QueueCreateOffline(const IssueDraft& draft, const std::string& backendKey,
                                                     std::string* outError) {
    UiThreadAffinity::WarnIfOnUiThread("OfflineQueueService::QueueCreateOffline"); // the insert can wait for seconds
    if (outError != nullptr) {
        outError->clear();
    }
    if (ConfigManager::Load().ReadOnlyMode) {
        LOG_WARN("OfflineQueueService::QueueCreateOffline blocked by read-only mode.");
        return 0;
    }
    // Before the cache is latched: the old file is still there for the first moments of a recreate and a row written
    // into it would be wiped with it.
    const smatchet::persistence::CacheEnqueueBlock createBlock = deps_.EnqueueBlock();
    if (createBlock != smatchet::persistence::CacheEnqueueBlock::None) {
        LOG_WARN("OfflineQueueService::QueueCreateOffline refused: the local cache cannot take a write (block=%d).",
                 static_cast<int>(createBlock));
        if (outError != nullptr) {
            *outError = smatchet::sync::CacheEnqueueBlockedMessage(createBlock);
        }
        return 0;
    }
    // DR6: this method runs off the UI thread, so take ONE atomic_load snapshot of the cache and use it for the whole
    // enqueue — the UI thread may swap the cache in StartRecreateLocalCacheDatabase between the null-check and the
    // EnqueuePendingCreate below. Holding the shared_ptr keeps it alive across that gap. Mirrors the ADR-0012 Backend
    // atomic-swap latched-handle pattern.
    std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        LOG_WARN("OfflineQueueService::QueueCreateOffline skipped: cache not initialized.");
        const smatchet::persistence::CacheEnqueueBlock late = deps_.EnqueueBlock();
        if (outError != nullptr && late != smatchet::persistence::CacheEnqueueBlock::None) {
            *outError = smatchet::sync::CacheEnqueueBlockedMessage(late); // the gate went up after the check above
        }
        return 0;
    }
    // The enqueuing context's backend namespace (multi-grid Slice 1c) — replay strictly matches this key, so a create
    // queued under Jira never replays against Plane.
    const std::string stampKey = backendKey.empty() ? deps_.CacheBackendKey() : backendKey;
    IssueDraft queued = draft;
    if (queued.QueuedAccount.empty()) { // a live create that failed brings the account it was submitted with
        queued.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(ConfigManager::Load(), stampKey);
    }
    const std::string payload = IssueDraftHelpers::ToJson(queued);
    // The live queue payload above is the FULL, unredacted draft — replay must reconstruct the
    // real field values. The audit copy is a SEPARATE, structurally-redacted view of the same
    // draft (security #10): `auditDraft` is the only form that touches the audit trail.
    const nlohmann::json auditDraft = MakeAuditDraft(IssueDraftHelpers::WithoutQueuedAccount(payload));
    try {
        LOG_TRACE("OfflineQueueService::QueueCreateOffline: stamping namespace=%s (%s) project=%s", stampKey.c_str(),
                  backendKey.empty() ? "focused pane at insert" : "latched by caller", draft.ProjectKey.c_str());
        const std::int64_t id = cache->EnqueuePendingCreate(stampKey, payload);
        LOG_INFO("OfflineQueueService: queued offline create id=%lld namespace=%s", static_cast<long long>(id),
                 stampKey.c_str());
        BackendAuditTrail::AppendResult("offline_queue_create", FieldEditAuditSource::Current(), std::string(),
                                        std::to_string(id), true, std::string(),
                                        nlohmann::json{{"pending_create_id", id}, {"draft", auditDraft}});
        // After the insert: never without a row.
        DropReplacedCreateAsync(draft.ReplacesPending, cache, stampKey, queued.QueuedAccount);
        RefreshSnapshotAsync(true);
        return id;
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::QueueCreateOffline failed: %s", ex.what());
        BackendAuditTrail::AppendResult("offline_queue_create", FieldEditAuditSource::Current(), std::string(),
                                        BackendAuditTrail::MakeOperationId("offline-queue"), false, ex.what(),
                                        nlohmann::json{{"draft", auditDraft}});
        return 0;
    }
}

namespace {

struct RowTally {
    int Done = 0;
    int Failed = 0;
};

// Runs `apply` for each row the user picked in the panel and records each outcome in the audit log. `apply` returns
// false when it changed no row; `refusal` is the reason recorded for that. `idMember` names the row id in the record.
RowTally ApplyToRows(const std::vector<std::int64_t>& ids, const char* auditAction, const char* idMember,
                     const char* refusal, const std::function<bool(std::int64_t)>& apply) {
    RowTally tally;
    for (const std::int64_t id : ids) {
        std::string error;
        try {
            if (!apply(id)) {
                error = refusal;
            }
        } catch (const std::exception& ex) {
            error = ex.what();
            if (error.empty()) {
                error = "Unknown error.";
            }
        } catch (...) {
            error = "Unknown exception.";
        }
        if (error.empty()) {
            ++tally.Done;
        } else {
            ++tally.Failed;
            LOG_WARN("OfflineQueueService: %s id=%lld failed: %s", auditAction, static_cast<long long>(id),
                     error.c_str());
        }
        BackendAuditTrail::AppendResult(auditAction, FieldEditAuditSource::Current(), std::string(), std::to_string(id),
                                        error.empty(), error, nlohmann::json{{idMember, id}});
    }
    return tally;
}

constexpr const char* kRowNotFound = "Row not found.";
constexpr const char* kRowGoneOrSending = "The row is gone, or is being sent right now.";

// ApplyToRows for `deleteAll`, one delete of all the failed rows `ids` that returns the ids it removed (#2985).
RowTally DeleteDeadRowsTogether(const std::vector<std::int64_t>& ids, const char* auditAction, const char* idMember,
                                const std::function<std::vector<std::int64_t>()>& deleteAll) {
    std::unordered_set<std::int64_t> removed;
    std::string error;
    try {
        const std::vector<std::int64_t> gone = deleteAll();
        removed.insert(gone.begin(), gone.end());
    } catch (const std::exception& ex) {
        error = *ex.what() != '\0' ? ex.what() : "Unknown error.";
    } catch (...) { // catch-all-ok: every row is reported as failed below
        error = "Unknown exception.";
    }
    return ApplyToRows(ids, auditAction, idMember, error.empty() ? kRowNotFound : error.c_str(),
                       [&removed](std::int64_t id) { return removed.count(id) != 0; });
}

} // namespace

::DeadLetterRestoreSummary
OfflineQueueService::RestoreDeadPendingCreates(const std::vector<std::int64_t>& originalIds) {
    return RestoreDeadPendingCreates_(deps_.CacheShared(), originalIds);
}

::DeadLetterRestoreSummary
OfflineQueueService::RestoreDeadPendingCreates_(const std::shared_ptr<ISyncCache>& cache,
                                                const std::vector<std::int64_t>& originalIds) {
    ::DeadLetterRestoreSummary summary;
    if (!cache || originalIds.empty()) {
        return summary;
    }
    // A new issue is re-queued as a FRESH create, an update as the update it was: the cache
    // restore applies `IssueDraftHelpers::ScrubFreshCreatePayload`
    // INSIDE its own transaction (CR-951-1, CR-959) — atomic with the restore, no full
    // dead-table pre-load, and no exception path that can skip the scrub.
    const RowTally rows =
        ApplyToRows(originalIds, "offline_dead_letter_restore", "original_pending_create_id", kRowNotFound,
                    [&](std::int64_t id) { return cache->RestoreDeadPendingCreate(id); });
    summary.Restored = rows.Done;
    summary.Failed = rows.Failed;
    RefreshSnapshotAsync(true);
    return summary;
}

::DeadFieldEditRestoreSummary
OfflineQueueService::RestoreDeadPendingFieldEdits(const std::vector<std::int64_t>& originalIds) {
    return RestoreDeadPendingFieldEdits_(deps_.CacheShared(), originalIds);
}

::DeadFieldEditRestoreSummary
OfflineQueueService::RestoreDeadPendingFieldEdits_(const std::shared_ptr<ISyncCache>& cache,
                                                   const std::vector<std::int64_t>& originalIds) {
    ::DeadFieldEditRestoreSummary summary;
    if (!cache || originalIds.empty()) {
        return summary;
    }
    const RowTally rows =
        ApplyToRows(originalIds, "offline_dead_letter_restore_field_edit", "original_pending_field_edit_id",
                    kRowNotFound, [&](std::int64_t id) { return cache->RestoreDeadPendingFieldEdit(id); });
    summary.Restored = rows.Done;
    summary.Failed = rows.Failed;
    RefreshSnapshotAsync(true);
    return summary;
}

::DeadLetterDeleteSummary OfflineQueueService::DeleteDeadPendingCreates(const std::vector<std::int64_t>& deadIds) {
    return DeleteDeadPendingCreates_(deps_.CacheShared(), deadIds);
}

::DeadLetterDeleteSummary OfflineQueueService::DeleteDeadPendingCreates_(const std::shared_ptr<ISyncCache>& cache,
                                                                         const std::vector<std::int64_t>& deadIds) {
    ::DeadLetterDeleteSummary summary;
    if (!cache || deadIds.empty()) {
        return summary;
    }
    const RowTally rows = DeleteDeadRowsTogether(deadIds, "offline_dead_letter_delete", "dead_id",
                                                 [&]() { return cache->DeleteDeadPendingCreates(deadIds); });
    summary.Deleted = rows.Done;
    summary.Failed = rows.Failed;
    RefreshSnapshotAsync(true);
    return summary;
}

::PendingQueueDeleteSummary OfflineQueueService::DeletePendingCreates(const std::vector<std::int64_t>& pendingIds) {
    return DeletePendingCreates_(deps_.CacheShared(), pendingIds);
}

::PendingQueueDeleteSummary OfflineQueueService::DeletePendingCreates_(const std::shared_ptr<ISyncCache>& cache,
                                                                       const std::vector<std::int64_t>& pendingIds) {
    ::PendingQueueDeleteSummary summary;
    if (!cache || pendingIds.empty()) {
        return summary;
    }
    const RowTally rows =
        ApplyToRows(pendingIds, "offline_queue_delete", "pending_create_id", kRowGoneOrSending, [&](std::int64_t id) {
            {
                std::lock_guard<std::mutex> lock(createSendMutex_);
                if (sendingCreateIds_.count(id) != 0) {
                    return false;
                }
            }
            return cache->DiscardPendingCreate(id);
        });
    summary.Deleted = rows.Done;
    summary.Failed = rows.Failed;
    RefreshSnapshotAsync(true);
    return summary;
}

std::int64_t OfflineQueueService::QueueFieldEditOffline(const std::string& issueKey, const std::string& fieldId,
                                                        const std::string& fieldsPayloadJson, std::string& outError,
                                                        const std::string& originalRichValue,
                                                        const std::string& originalValue, bool hasOriginalValue,
                                                        const std::string& backendKey,
                                                        const std::string& queuedAccount) {
    PendingFieldEditRecord edit;
    edit.BackendKey = backendKey;
    edit.IssueKey = issueKey;
    edit.FieldId = fieldId;
    edit.FieldsPayloadJson = fieldsPayloadJson;
    edit.OriginalRichValue = originalRichValue;
    edit.OriginalValue = originalValue;
    edit.HasOriginalValue = hasOriginalValue;
    edit.QueuedAccount = queuedAccount;
    return AddFieldEditRow(edit, false, outError);
}

std::int64_t OfflineQueueService::KeepFieldEditRow(const PendingFieldEditRecord& edit, std::string& outError) {
    return AddFieldEditRow(edit, true, outError);
}

void OfflineQueueService::SettleFieldEditRow(std::int64_t ticket) {
    heldFieldEdits_.Settle(ticket);
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (cache) {
        DeleteSettledFieldEditRows(*cache);
    }
}

// Needs no send gate: a row is held until it is gone, and BeginFieldEditSend reads the table after it asked for holds.
void OfflineQueueService::DeleteSettledFieldEditRows(ISyncCache& cache) {
    for (const smatchet::sync::HeldFieldEditRows::Row& row : heldFieldEdits_.SettledIn(cache)) {
        try {
            cache.DeletePendingFieldEdit(row.Id);
            heldFieldEdits_.Release(row.Ticket);
        } catch (const std::exception& ex) {
            // Still held, so this process does not send it again; the next start asks the tracker first.
            LOG_WARN("OfflineQueueService: the kept row id=%lld of a settled edit could not be deleted yet: %s",
                     static_cast<long long>(row.Id), ex.what());
        }
    }
}

void OfflineQueueService::QueueKeptFieldEditRow(std::int64_t ticket, std::int64_t queuedId) {
    {
        std::lock_guard<std::mutex> gate(fieldEditSendMutex_);
        const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
        const std::int64_t kept = cache ? heldFieldEdits_.RowIn(*cache, ticket) : 0;
        try {
            if (kept != 0 && sendingFieldEditIds_.count(queuedId) == 0 && cache->DeletePendingFieldEdit(queuedId)) {
                heldFieldEdits_.Release(ticket);
                LOG_INFO("OfflineQueueService: the kept row id=%lld takes the place of the queued row id=%lld",
                         static_cast<long long>(kept), static_cast<long long>(queuedId));
            }
        } catch (const std::exception& ex) {
            LOG_WARN("OfflineQueueService: the queued row id=%lld stays instead of the kept row id=%lld: %s",
                     static_cast<long long>(queuedId), static_cast<long long>(kept), ex.what());
        }
    }
    SettleFieldEditRow(ticket); // nothing is left to settle once it is released
    RefreshSnapshotAsync(true);
}

std::int64_t OfflineQueueService::AddFieldEditRow(const PendingFieldEditRecord& asked, bool held,
                                                  std::string& outError) {
    outError.clear();
    const std::string& issueKey = asked.IssueKey;
    const std::string& fieldId = asked.FieldId;
    const TrackerConfig cfg = ConfigManager::Load();
    if (cfg.ReadOnlyMode) {
        outError = "Read-only mode is enabled in Preferences.";
        LOG_WARN("OfflineQueueService: field edit blocked by read-only mode issue=%s field=%s", issueKey.c_str(),
                 fieldId.c_str());
        return 0;
    }
    // Runs on the field-edit worker (Pillar 6 queue-first) — latch the cache once. Same DR6
    // reasoning as QueueCreateOffline: the UI thread may swap the cache mid-enqueue.
    // Before the cache is latched: the old file is still there for the first moments of a recreate and an edit queued
    // into it would be wiped with it.
    const smatchet::persistence::CacheEnqueueBlock editBlock = deps_.EnqueueBlock();
    if (editBlock != smatchet::persistence::CacheEnqueueBlock::None) {
        outError = smatchet::sync::CacheEnqueueBlockedMessage(editBlock);
        LOG_WARN("OfflineQueueService: field edit refused: the local cache cannot take a write (block=%d) "
                 "issue=%s field=%s",
                 static_cast<int>(editBlock), issueKey.c_str(), fieldId.c_str());
        return 0;
    }
    std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        const smatchet::persistence::CacheEnqueueBlock late = deps_.EnqueueBlock();
        outError = late != smatchet::persistence::CacheEnqueueBlock::None
                       ? smatchet::sync::CacheEnqueueBlockedMessage(late)
                       : SmatchetLocalization::T("offline.cache_unavailable",
                                                 "Local cache is unavailable, so this edit cannot be queued "
                                                 "offline. Restart Smatchet or check Preferences -> "
                                                 "General -> Local database.");
        return 0;
    }
    if (issueKey.empty() || fieldId.empty() || asked.FieldsPayloadJson.empty()) {
        outError = "This edit could not be queued offline (incomplete edit data). Retry the edit once Tracker is "
                   "reachable.";
        return 0;
    }
    try {
        // Stamp the backend namespace of the pane the edit was made in (multi-grid Slice 1c) — see
        // QueueCreateOffline.
        PendingFieldEditRecord edit = asked;
        if (edit.BackendKey.empty()) {
            edit.BackendKey = deps_.CacheBackendKey();
        }
        if (edit.QueuedAccount.empty()) {
            edit.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(cfg, edit.BackendKey);
        }
        if (held) {
            // The send gate: a replay pass that runs now either reads the table before the row is in it, or finds the
            // hold when it wants to send.
            std::lock_guard<std::mutex> gate(fieldEditSendMutex_);
            const std::int64_t kept = cache->AddPendingFieldEdit(edit);
            const std::int64_t ticket = heldFieldEdits_.Hold(cache, kept);
            LOG_INFO("OfflineQueueService: kept an unfinished field edit id=%lld issue=%s field=%s",
                     static_cast<long long>(kept), issueKey.c_str(), fieldId.c_str());
            return ticket;
        }
        const std::int64_t id = cache->AddPendingFieldEdit(edit);
        LOG_INFO("OfflineQueueService: queued offline field edit id=%lld issue=%s field=%s", static_cast<long long>(id),
                 issueKey.c_str(), fieldId.c_str());
        BackendAuditTrail::AppendResult("offline_queue_field_edit", FieldEditAuditSource::Current(), issueKey,
                                        std::to_string(id), true, std::string(),
                                        nlohmann::json{{"pending_field_edit_id", id}, {"field_id", fieldId}});
        RefreshSnapshotAsync(true);
        return id;
    } catch (const std::exception& ex) {
        outError = "Saving this edit to the offline queue failed (local database error). Retry the edit once "
                   "Tracker is reachable.";
        LOG_ERROR("OfflineQueueService: queueing a field edit failed: %s", ex.what());
        BackendAuditTrail::AppendResult("offline_queue_field_edit", FieldEditAuditSource::Current(), issueKey,
                                        BackendAuditTrail::MakeOperationId("offline-field-queue"), false, ex.what(),
                                        nlohmann::json{{"field_id", fieldId}});
        return 0;
    }
}

bool OfflineQueueService::MayHaveQueuedFieldEdit(const std::string& backendKey, const std::string& issueKey,
                                                 const std::string& fieldId) const {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return true; // withdrawn for a repair, or one that failed: the queue is still on disk
    }
    try {
        const std::vector<PendingFieldEditRecord> rows = cache->LoadPendingFieldEdits();
        return std::any_of(rows.begin(), rows.end(), [&](const PendingFieldEditRecord& row) {
            return row.BackendKey == backendKey && row.IssueKey == issueKey && row.FieldId == fieldId &&
                   !heldFieldEdits_.IsHeld(*cache, row.Id);
        });
    } catch (const std::exception& ex) {
        LOG_WARN("OfflineQueueService: the queue could not be read, so an earlier edit of issue=%s field=%s may wait "
                 "in it: %s",
                 issueKey.c_str(), fieldId.c_str(), ex.what());
        return true;
    }
}

std::vector<PendingFieldEditRecord> OfflineQueueService::GetPendingFieldEdits() const {
    // Held for the read: workers call this, and a cache rebuild must not free the cache under them.
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return {};
    }
    try {
        std::vector<PendingFieldEditRecord> rows = cache->LoadPendingFieldEdits();
        DropRowsStillInMemory(heldFieldEdits_, *cache, rows);
        return rows;
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::GetPendingFieldEdits failed: %s", ex.what());
        return {};
    } catch (...) {
        LOG_ERROR("OfflineQueueService::GetPendingFieldEdits failed: unknown exception");
        return {};
    }
}

std::vector<DeadPendingFieldEdit> OfflineQueueService::GetDeadPendingFieldEdits() const {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache) {
        return {};
    }
    try {
        std::vector<DeadPendingFieldEdit> dead = cache->LoadDeadPendingFieldEdits();
        if (const smatchet::sync::QueuedRowDiscards* const discards = deps_.QueuedDiscards()) {
            std::vector<PendingFieldEditRecord> live;
            discards->DropHeldRows(SyncQueue::FieldEdits, live, dead);
        }
        return dead;
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::GetDeadPendingFieldEdits failed: %s", ex.what());
        return {};
    } catch (...) {
        LOG_ERROR("OfflineQueueService::GetDeadPendingFieldEdits failed: unknown exception");
        return {};
    }
}

namespace {

// The field `fieldId` in `tracker`'s catalog; null when no pane shows that tracker, its catalog is not loaded, or the
// field is not in it. The result shares the snapshot's lifetime, so a catalog swap cannot free it.
std::shared_ptr<const TrackerField> FindCatalogField(const QueuedRowTracker& tracker, const std::string& fieldId) {
    if (!tracker.Fields) {
        return nullptr;
    }
    const auto it = std::find_if(tracker.Fields->begin(), tracker.Fields->end(),
                                 [&](const TrackerField& f) { return f.Id == fieldId; });
    return it == tracker.Fields->end() ? nullptr : std::shared_ptr<const TrackerField>(tracker.Fields, &(*it));
}

} // namespace

bool OfflineQueueService::RebuildScalarResolutionPayload(const PendingFieldEditRecord& row,
                                                         const QueuedRowTracker& tracker, nlohmann::json& payload,
                                                         const std::string& payloadKey,
                                                         const std::string& resolvedValue) const {
    // Scalar (#854): rebuild the payload through the SAME production builder the live edit path uses
    // (`BuildFieldPayload` -> `BuildValue`), so a structured field (single/multi-select, status,
    // priority, issuetype, user, component, cascading, labels) keeps its `{"id":...}` / array shape
    // instead of being clobbered with the bare display string (which Jira rejects with HTTP 400 ->
    // retry -> dead-letter -> silent data loss). `mine`/`theirs` are display labels and `BuildValue`
    // resolves them (by id OR label) exactly as on a normal edit. Genuinely string-valued fields
    // (summary, free text) naturally come back as a bare string, so no special-casing is needed. The
    // text is first mapped to the field's values (one per entry of a multi-value field, ids for option names).
    // Without the field schema or the mutations builder the text is written as it is, and only over a queued plain
    // text. A value that cannot be mapped, or that the builder REJECTS, is never written: that shape would
    // dead-letter on replay.
    const auto keepSuspended = [&row](const std::string& reason) {
        LOG_WARN("OfflineQueueService::ResolveFieldEditConflict id=%lld field=%s — the chosen value cannot be sent "
                 "(%s); the edit stays suspended",
                 static_cast<long long>(row.Id), row.FieldId.c_str(), reason.c_str());
        return false;
    };
    if (!tracker.Fields) {
        return keepSuspended("no open view shows the tracker this edit belongs to");
    }
    const std::shared_ptr<const TrackerField> field = FindCatalogField(tracker, row.FieldId);
    const std::shared_ptr<ITrackerIssueMutations> mutations = field ? tracker.Mutations : nullptr;
    if (!mutations) {
        const auto queued = payload.find(payloadKey);
        if (queued == payload.end() || !tracker_field_text::IsPlainTextValue(*queued)) {
            return keepSuspended("the field's options are not loaded");
        }
        *queued = resolvedValue;
        return true;
    }
    const Result<std::vector<std::string>> values =
        tracker_field_text::ValuesFromText(*field, resolvedValue, ChoiceRefFor(row.BackendKey));
    if (!values) {
        return keepSuspended(values.error());
    }
    Result<nlohmann::json, TrackerError> built = mutations->BuildFieldPayload(*field, values.value());
    if (!built) {
        return keepSuspended(built.error().Detail);
    }
    payload = std::move(built.value());
    return true;
}

// True when `now` is the very object `latched` was taken from. By owner: an expired one never matches a new cache.
static bool IsSameCache(const std::weak_ptr<const void>& latched, const std::shared_ptr<ISyncCache>& now) {
    return !latched.owner_before(now) && !now.owner_before(latched);
}

bool OfflineQueueService::ResolveFieldEditConflict(std::int64_t id, const std::string& resolvedValue,
                                                   const std::string& richKind, const std::string& kind) {
    FieldEditResolution resolution;
    resolution.Id = id;
    resolution.Value = resolvedValue;
    resolution.RichKind = richKind;
    resolution.Kind = kind;
    return ResolveFieldEditConflict_(deps_.CacheShared(), resolution);
}

bool OfflineQueueService::ResolveFieldEditConflictIn(const std::weak_ptr<const void>& database,
                                                     const FieldEditResolution& resolution) {
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (cache && !IsSameCache(database, cache)) {
        LOG_WARN("OfflineQueueService::ResolveFieldEditConflict id=%lld: the local cache was recreated since; nothing "
                 "was changed",
                 static_cast<long long>(resolution.Id));
        return false;
    }
    return ResolveFieldEditConflict_(cache, resolution);
}

bool OfflineQueueService::ResolveFieldEditConflict_(const std::shared_ptr<ISyncCache>& cache,
                                                    const FieldEditResolution& resolution) {
    if (!cache) {
        return false;
    }
    const std::int64_t id = resolution.Id;
    const std::string& resolvedValue = resolution.Value;
    const std::string& richKind = resolution.RichKind;
    const std::string& kind = resolution.Kind;
    ScopeExit republish([this]() { RefreshSnapshotAsync(true); });
    // ADR-0016 resolution shapes. A rich `text` resolution reconverts the resolved Markdown to
    // ADF/HTML via `richKind` (`markdown` keeps it as it is) and writes it into the payload key. A `scalar` resolution
    // rebuilds the payload through the production `BuildFieldPayload` builder so structured fields keep
    // their `{"id":...}` / array shape (#854 — a bare display string dead-letters with HTTP 400).
    // An `unverified` resolution ("Force Mine") keeps the original queued payload, minus an Original Estimate
    // edit's copy of the remaining estimate. A queued sprint / estimate edit is rebuilt in its own shape (sprint id /
    // `timetracking` object). A `scalar_mine` resolution ("Use Mine") keeps the queued payload as it is: the
    // dialog's text can lack the user's value, or name it in a form the builder does not take (#3291).
    const bool isUnverified = (kind == "unverified");
    const bool isScalarMine = (kind == "scalar_mine");
    const bool isRichText = (kind != "scalar" && !isUnverified && !isScalarMine);
    try {
        try {
            auto existing = cache->LoadPendingFieldEdits();
            const auto rowIt =
                std::find_if(existing.begin(), existing.end(), [&](const auto& row) { return row.Id == id; });
            if (rowIt != existing.end()) {
                const auto& row = *rowIt;
                if (isUnverified || isScalarMine) {
                    // Force Mine: replay the original backend-format payload; only the conflict flag +
                    // bases are cleared by ResolveFieldEditConflict. An Original Estimate edit drops its copy
                    // of the remaining estimate, which could not be re-read: the replay then sends only the
                    // edited estimate, skips the re-fetch (#2332), and never writes that stale copy back.
                    std::string forced;
                    if (!(isScalarMine ? ScalarMinePayload(row, forced) : ForceMinePayload(row, forced))) {
                        LOG_WARN("OfflineQueueService::ResolveFieldEditConflict id=%lld field=%s — the queued "
                                 "payload holds no edit to send; the edit stays suspended",
                                 static_cast<long long>(id), row.FieldId.c_str());
                        return false;
                    }
                    cache->ResolveFieldEditConflict(id, forced);
                    return true;
                }
                nlohmann::json newPayload;
                {
                    // Malformed stored payload → rebuild from the key.
                    std::string parseErr;
                    newPayload = smatchet::json_safe::ParseBounded(row.FieldsPayloadJson, parseErr);
                    if (!parseErr.empty()) {
                        newPayload = nlohmann::json::object();
                    }
                }
                std::string payloadKey = row.FieldId;
                if (!newPayload.contains(payloadKey)) {
                    const std::string altKey = row.FieldId + "_html";
                    if (newPayload.contains(altKey))
                        payloadKey = altKey;
                }
                // The row's own tracker, not the focused pane's: that one can be another site, or another tracker
                // (#2979).
                const QueuedRowTracker tracker =
                    isRichText ? QueuedRowTracker() : deps_.TrackerForQueuedRow(row.BackendKey);
                std::string queuedSprintId;
                if (!isRichText && !tracker.Fields &&
                    TrackerFieldPayloadPure::TryParseSprintAddPayload(newPayload, queuedSprintId)) {
                    // Digits are an id or a sprint's name; only that site's sprints tell which. An estimate needs none.
                    LOG_WARN("OfflineQueueService::ResolveFieldEditConflict id=%lld field=%s — no open view shows the "
                             "edit's tracker site; the edit stays suspended",
                             static_cast<long long>(id), row.FieldId.c_str());
                    return false;
                }
                nlohmann::json specialPayload;
                const TrackerFieldPayloadPure::SpecialPayloadRebuild special =
                    isRichText ? TrackerFieldPayloadPure::SpecialPayloadRebuild::NotSpecial
                               : TrackerFieldPayloadPure::RebuildSpecialQueuedPayload(
                                     row.FieldId, newPayload, FindCatalogField(tracker, row.FieldId).get(),
                                     resolvedValue, specialPayload);
                if (special == TrackerFieldPayloadPure::SpecialPayloadRebuild::Unresolvable) {
                    LOG_WARN("OfflineQueueService::ResolveFieldEditConflict id=%lld field=%s — the chosen value is "
                             "not one known sprint or a non-empty estimate; the edit stays suspended",
                             static_cast<long long>(id), row.FieldId.c_str());
                    return false;
                }
                if (special == TrackerFieldPayloadPure::SpecialPayloadRebuild::Rebuilt) {
                    newPayload = std::move(specialPayload);
                } else if (isRichText) {
                    newPayload[payloadKey] = RichTextPayloadValue(richKind, resolvedValue);
                } else if (!RebuildScalarResolutionPayload(row, tracker, newPayload, payloadKey, resolvedValue)) {
                    return false;
                }
                cache->ResolveFieldEditConflict(id, newPayload.dump());
                return true;
            }
        } catch (...) { // catch-all-ok: load/find failure → log-and-skip below (never fabricate a payload)
        }
        // Row not found (or load threw): there is no real field key to write under, so a fabricated
        // payload would lose the field key and misapply / dead-letter on the next replay. Leave the
        // row untouched — it stays conflict-suspended and the user can retry resolution. (ADR-0016.)
        LOG_WARN("OfflineQueueService::ResolveFieldEditConflict id=%lld — pending row not loadable; skipping (no "
                 "fabricated payload)",
                 static_cast<long long>(id));
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::ResolveFieldEditConflict id=%lld err=%s", static_cast<long long>(id),
                  ex.what());
    }
    return false;
}

OfflineRowActionResult OfflineQueueService::RunRowActionIn(const std::weak_ptr<const void>& database,
                                                           const OfflineRowActionRequest& request) {
    OfflineRowActionResult total;
    total.Failed = static_cast<int>(request.Size());
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared(); // one handle for the whole request
    if (!cache || !IsSameCache(database, cache)) {
        LOG_WARN("OfflineQueueService::RunRowActionIn: the local cache is gone or was recreated since; %d row(s) left "
                 "alone",
                 total.Failed);
        return total;
    }
    total.Done += DeleteDeadPendingCreates_(cache, request.DeleteDeadCreates).Deleted;
    total.Done += DeleteDeadPendingFieldEdits_(cache, request.DeleteDeadFieldEdits).Deleted;
    total.Done += RestoreDeadPendingCreates_(cache, request.RestoreCreates).Restored;
    total.Done += RestoreDeadPendingFieldEdits_(cache, request.RestoreFieldEdits).Restored;
    total.Failed -= total.Done;
    return total;
}

::PendingFieldEditDeleteSummary OfflineQueueService::DeletePendingFieldEdits(const std::vector<std::int64_t>& ids) {
    return DeletePendingFieldEdits_(deps_.CacheShared(), ids);
}

::PendingFieldEditDeleteSummary OfflineQueueService::DeletePendingFieldEdits_(const std::shared_ptr<ISyncCache>& cache,
                                                                              const std::vector<std::int64_t>& ids) {
    ::PendingFieldEditDeleteSummary summary;
    if (!cache || ids.empty()) {
        return summary;
    }
    const RowTally rows = ApplyToRows(ids, "offline_queue_field_edit_delete", "pending_field_edit_id",
                                      kRowGoneOrSending, [&](std::int64_t id) {
                                          // The send gate: a row is deleted before its send, or not at all.
                                          std::lock_guard<std::mutex> gate(fieldEditSendMutex_);
                                          if (sendingFieldEditIds_.count(id) != 0) {
                                              return false;
                                          }
                                          const bool deleted = cache->DeletePendingFieldEdit(id);
                                          summary.Missing += deleted ? 0 : 1;
                                          return deleted;
                                      });
    summary.Deleted = rows.Done;
    summary.Failed = rows.Failed;
    RefreshSnapshotAsync(true);
    return summary;
}

::DeadFieldEditDeleteSummary
OfflineQueueService::DeleteDeadPendingFieldEdits(const std::vector<std::int64_t>& deadIds) {
    return DeleteDeadPendingFieldEdits_(deps_.CacheShared(), deadIds);
}

::DeadFieldEditDeleteSummary
OfflineQueueService::DeleteDeadPendingFieldEdits_(const std::shared_ptr<ISyncCache>& cache,
                                                  const std::vector<std::int64_t>& deadIds) {
    ::DeadFieldEditDeleteSummary summary;
    if (!cache || deadIds.empty()) {
        return summary;
    }
    const RowTally rows = DeleteDeadRowsTogether(deadIds, "offline_dead_field_edit_delete", "dead_field_edit_id",
                                                 [&]() { return cache->DeleteDeadPendingFieldEdits(deadIds); });
    summary.Deleted = rows.Done;
    summary.Failed = rows.Failed;
    RefreshSnapshotAsync(true);
    return summary;
}

// --- Phase 1C: replay loops + replay-timer accessors ------------------------------------

void OfflineQueueService::PushReplayTimersForward(const std::string& key,
                                                  std::chrono::steady_clock::time_point pushTo) {
    createSchedule_->PushForward(key, pushTo);
    fieldEditSchedule_->PushForward(key, pushTo);
}

void OfflineQueueService::RestartReplayTimersNow(std::chrono::steady_clock::time_point now) {
    createSchedule_->RestartAll(now);
    fieldEditSchedule_->RestartAll(now);
}

bool OfflineQueueService::LoadFieldEditsToReplay(ISyncCache& cache, const std::string& backendKey,
                                                 std::vector<PendingFieldEditRecord>& outRows) const {
    try {
        outRows = cache.LoadPendingFieldEdits();
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService::TickOfflineFieldEdits load failed: %s", ex.what());
        return false;
    }
    DropRowsStillInMemory(heldFieldEdits_, cache, outRows);
    // Backend-scoped replay (multi-grid Slice 1c): only rows queued against THIS context's
    // backend are replayed; other backends' rows stay queued for their own context.
    FilterRowsToReplayBackendKey(outRows, backendKey, "TickOfflineFieldEdits");
    return true;
}

void OfflineQueueService::TickOfflineFieldEdits() {
    // The view is loaded whatever the gates below say: the status bar and the queue panel read it too.
    if (!EnsureSnapshotLoaded()) {
        return;
    }
    if (Snapshot()->PendingEdits.empty()) {
        return;
    }
    for (const LatchedReplayBackend& target : deps_.LatchReplayTargets()) {
        StartFieldEditPass(target);
    }
}

void OfflineQueueService::StartFieldEditPass(const LatchedReplayBackend& latched) {
    // The key, the client and the generation come from one latch: a site switch between separate reads would send these
    // rows to the other site (#2871).
    // The role handles are strong (debt 2026-06-07): the background task below captures them, so a live backend swap
    // or pane-context retirement mid-replay cannot dangle them, and the replay completes against this client.
    const std::string& backendKey = latched.CacheKey;
    // Pillar 2: decided from the published view — no worker and no SQLite while nothing is queued here.
    // Conflict-suspended rows wait for the user, so they start no pass.
    if (!HasReplayableRow(Snapshot()->PendingEdits, backendKey,
                          [](const PendingFieldEditRecord& row) { return !row.HasMergeConflict; })) {
        return;
    }
    const ReplayGate gate = deps_.AskReplayGate(backendKey);
    if (gate == ReplayGate::Wait || IsReplayPaused(backendKey)) {
        return;
    }
    // Latched like the client: StartRecreateLocalCacheDatabase may swap the cache meanwhile.
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache || !latched.Reader || !latched.Mutations) {
        return;
    }
    const std::shared_ptr<ReplayPass> pass = fieldEditSchedule_->TryBegin(backendKey, ConfigManager::ChangeCount());
    if (!pass) {
        return;
    }

    IOfflineQueueDeps& depsRef = deps_;
    try {
        LaunchReplayPass(deps_, [this, &depsRef, pass, gate, latched, cache]() {
            const std::uint64_t settingsAtStart = ConfigManager::ChangeCount(); // read before any row looks at them
            FieldEditReplayTally tally;
            // On every exit, a throw included, or the queue would never be sent again (DR5). The view is republished
            // first, so the next tick decides from what this pass left.
            ScopeExit endPass([this, &tally, settingsAtStart, cache, pass]() {
                PublishSnapshot(*cache);
                if (tally.Held && tally.Failures == 0) { // a failed send keeps its backoff
                    pass->HeldAtSettings(settingsAtStart);
                }
                pass->End();
            });

            if (gate == ReplayGate::CheckFirst && !depsRef.CheckTargetAnswers(latched)) {
                pass->NextIn(std::chrono::seconds(0)); // the gate says when to ask again
                return;
            }
            std::vector<PendingFieldEditRecord> pending;
            if (!LoadFieldEditsToReplay(*cache, latched.CacheKey, pending)) {
                return;
            }

            for (const auto& row : pending) {
                if (depsRef.IsShuttingDown()) {
                    break; // the rows stay queued, with no attempt spent
                }
                if (row.HasMergeConflict ||
                    !smatchet::sync::IsStillQueued(*cache, depsRef.QueuedDiscards(), SyncQueue::FieldEdits, row.Id)) {
                    continue;
                }
                ReplayOneFieldEdit(row, cache.get(), latched.Reader.get(), latched.Mutations.get(), depsRef, tally);
            }

            if (tally.Successes > 0) {
                // The pane this pass ran for is read again, wherever the focus is now. It checks that pane's
                // generation, so rows of the site it left never reach the site it switched to (issue #1081); they stay
                // cached.
                depsRef.ShowCreatedIssues(latched, {});
            }
            if (tally.Successes > 0 || tally.Failures > 0 || tally.Archived > 0 || tally.CacheOpFailures > 0) {
                LOG_INFO("OfflineQueueService: offline field edit replay finished successes=%d failures=%d "
                         "archived=%d cache_op_failures=%d",
                         tally.Successes, tally.Failures, tally.Archived, tally.CacheOpFailures);
            }

            std::chrono::seconds delay{5};
            if (!tally.RanUpdate && !pending.empty()) {
                delay = std::chrono::seconds(300);
            } else if ((tally.Failures > 0 || tally.Held) && tally.Successes == 0) {
                delay = std::chrono::seconds(30);
            }
            pass->NextIn(delay);
        });
    } catch (const std::exception& ex) {
        LOG_WARN("OfflineQueueService: could not start a field-edit replay pass: %s", ex.what());
    }
}

bool OfflineQueueService::RunFieldEditCacheMutation(const char* action, std::int64_t id,
                                                    const std::function<void()>& fn, FieldEditReplayTally& tally) {
    try {
        fn();
        return true;
    } catch (const std::exception& ex) {
        ++tally.CacheOpFailures;
        LOG_ERROR("OfflineQueueService::TickOfflineFieldEdits %s failed id=%lld err=%s", action,
                  static_cast<long long>(id), ex.what());
        return false;
    } catch (...) {
        ++tally.CacheOpFailures;
        LOG_ERROR("OfflineQueueService::TickOfflineFieldEdits %s failed id=%lld err=unknown exception", action,
                  static_cast<long long>(id));
        return false;
    }
}

OfflineQueueService::FieldEditConflictOutcome
OfflineQueueService::EvaluateFieldEditConflict(const PendingFieldEditRecord& row, nlohmann::json& fieldsPayload,
                                               ISyncCache* cache, ITrackerIssueReader* reader,
                                               FieldEditReplayTally& tally) {
    // Decide which base this row captured: rich (3-way text merge) vs scalar (2-way display
    // compare). A row with neither base keeps last-write-wins (documented residue, ADR-0016).
    // Scalar presence keys on the HasOriginalValue flag (NOT emptiness) so a genuinely BLANK
    // captured base is still conflict-checked instead of mistaken for a legacy no-base row.
    const bool hasRichBase = !row.OriginalRichValue.empty();
    const bool hasScalarBase = row.HasOriginalValue;
    // An estimate edit usually also carries the OTHER estimate, copied when it was queued; it is re-read from the
    // tracker below so the replay never writes that stale copy over a change made meanwhile. A Remaining Estimate
    // edit always re-reads (it is sent with the current original, when there is one); an Original Estimate edit without
    // the copy (Force Mine dropped it) replays without the re-read.
    const bool estimatePayload = TrackerFieldPayloadPure::OtherEstimateFieldId(row.FieldId) != nullptr &&
                                 fieldsPayload.is_object() && fieldsPayload.contains("timetracking") &&
                                 (!TrackerFieldPayloadPure::EstimateEditCanBeSentAlone(row.FieldId) ||
                                  TrackerFieldPayloadPure::CarriesUntouchedEstimate(row.FieldId, fieldsPayload));
    if ((!hasRichBase && !hasScalarBase && !estimatePayload) || !fieldsPayload.is_object()) {
        return FieldEditConflictOutcome::Proceed;
    }

    // Single server re-fetch shared by both kinds. Decision (c): a based edit never dies
    // silently — a transient failure or an answer that cannot be read (a captive portal's page) retries
    // (until the cap, then asks); a permanent failure (4xx) asks immediately.
    std::vector<CachedTicket> freshTickets;
    bool fetchOk = false;
    bool fetchErrTransient = false;
    try {
        const TrackerConfig cfgForFetch = ConfigManager::Load();
        const std::vector<std::string> keysForFetch = {row.IssueKey};
        auto fetchResult = reader->FetchIssuesForKeys(cfgForFetch, keysForFetch, ViewsForFieldReread(row.FieldId));
        fetchOk = static_cast<bool>(fetchResult);
        if (fetchOk) {
            freshTickets = std::move(fetchResult.value());
        } else {
            // N12 item 13: the backend's structured kind decides retryability — no text sniff.
            fetchErrTransient = fetchResult.error().KeepsCachedData();
            if (fetchResult.error().WaitsForSetup) {
                LeaveFieldEditQueued(row, *cache, fetchResult.error().Detail, tally);
                return FieldEditConflictOutcome::Held;
            }
        }
    } catch (const std::exception& ex) {
        fetchOk = false;
        fetchErrTransient = false; // a thrown re-fetch is a bug shape, not a transport signal
        LOG_WARN("TickOfflineFieldEdits: conflict re-fetch threw issue=%s field=%s err=%s", row.IssueKey.c_str(),
                 row.FieldId.c_str(), ex.what());
    } catch (...) {
        fetchOk = false;
        fetchErrTransient = false;
        LOG_WARN("TickOfflineFieldEdits: conflict re-fetch threw (unknown) issue=%s field=%s", row.IssueKey.c_str(),
                 row.FieldId.c_str());
    }

    if (HoldFieldEditForOtherSite(row, *cache, tally)) {
        return FieldEditConflictOutcome::Held; // the settings changed during the re-read: it may be another site's
                                               // issue
    }

    // An estimate edit with no captured base takes this path too when its payload carries the untouched
    // sibling estimate as queued: replaying it unverified could overwrite a newer server value. It retries
    // while the failure is transient, then asks the user, like a based edit.
    if (!fetchOk || freshTickets.empty()) {
        const bool transient = fetchOk ? true : fetchErrTransient;
        if (fetchErrTransient) {
            deps_.RequestConnectivityProbe(
                row.BackendKey); // in an outage a based edit fails here, before its write is tried
        }
        if (transient && !OfflineQueueReplayPolicy::ShouldArchive(row.Attempts + 1)) {
            // Transient + below cap: retry next tick (caller bumps attempts). Never a silent replay.
            LOG_INFO("TickOfflineFieldEdits: re-fetch unavailable (transient) issue=%s field=%s — retry next tick",
                     row.IssueKey.c_str(), row.FieldId.c_str());
            return FieldEditConflictOutcome::RetryTransient;
        }
        // Permanent error, OR transient that would hit the cap → ask the user (never dead-letter).
        LOG_WARN("TickOfflineFieldEdits: server value unverifiable issue=%s field=%s — recording unverified conflict",
                 row.IssueKey.c_str(), row.FieldId.c_str());
        return RecordUnverifiedFieldEditConflict(row, fieldsPayload, cache, tally);
    }

    const CachedTicket& fresh = freshTickets.front();
    // Also an Original Estimate edit queued without the other one: the issue has been read, so nothing is left to Jira.
    if (const char* const otherEstimate = TrackerFieldPayloadPure::OtherEstimateFieldId(row.FieldId)) {
        TrackerFieldPayloadPure::RefreshUntouchedEstimate(row.FieldId, fresh.GetFieldValue(otherEstimate),
                                                          fieldsPayload);
    }
    if (hasRichBase) {
        return ResolveFieldEditThreeWayMerge(row, fieldsPayload, fresh, cache, tally);
    }
    if (!hasScalarBase) {
        return FieldEditConflictOutcome::Proceed;
    }
    if (smatchet::IsBoardFieldId(row.FieldId) && fresh.fieldValues.count(row.FieldId) == 0) {
        // The issue was read, its project board was not: "no value" would be a guess (#2935).
        // This cannot tell a short outage from an issue the board read never reaches, so it tries again before it asks.
        if (!OfflineQueueReplayPolicy::ShouldArchive(row.Attempts + 1)) {
            LOG_INFO("TickOfflineFieldEdits: board value not read issue=%s field=%s — retry next tick",
                     row.IssueKey.c_str(), row.FieldId.c_str());
            return FieldEditConflictOutcome::RetryTransient;
        }
        LOG_WARN("TickOfflineFieldEdits: board value not read issue=%s field=%s — recording unverified conflict",
                 row.IssueKey.c_str(), row.FieldId.c_str());
        return RecordUnverifiedFieldEditConflict(row, fieldsPayload, cache, tally);
    }
    // A new issue's row keeps the description as typed until the next sync, while the tracker can keep another form of
    // it (GitHub: "@login" for a mention token). That is no change by anybody.
    std::string shownBase = row.OriginalValue;
    if (row.FieldId == "description") {
        shownBase = reader->ResolveDisplayValue(row.FieldId, nullptr, row.OriginalValue);
        if (!OfflineFieldConflictPolicy::ServerMovedFromCapturedBase(true, shownBase,
                                                                     fresh.GetFieldValue(row.FieldId))) {
            return FieldEditConflictOutcome::Proceed;
        }
    }
    return ResolveFieldEditScalarConflict(row, shownBase, fieldsPayload, fresh, cache, tally);
}

OfflineQueueService::FieldEditConflictOutcome
OfflineQueueService::RecordUnverifiedFieldEditConflict(const PendingFieldEditRecord& row,
                                                       const nlohmann::json& fieldsPayload, ISyncCache* cache,
                                                       FieldEditReplayTally& tally) {
    // Best-effort "mine" display for the modal: the queued value for the field, stringified.
    std::string mine;
    TrackerFieldPayloadPure::TryDescribeQueuedFieldValue(row.FieldId, fieldsPayload, true, mine);
    nlohmann::json ctx;
    ctx["kind"] = "unverified";
    ctx["mine"] = mine;
    ctx["fieldId"] = row.FieldId;
    const std::string auditOp = BackendAuditTrail::MakeOperationId("offline-field-conflict");
    const nlohmann::json auditData{
        {"pending_field_edit_id", row.Id}, {"field_id", row.FieldId}, {"kind", "unverified"}};
    BackendAuditTrail::AppendBegin("offline_field_edit_conflict", FieldEditAuditSource::Current(), row.IssueKey,
                                   auditOp, auditData);
    RunFieldEditCacheMutation(
        "mark_field_edit_conflict_unverified", row.Id,
        [&]() { cache->MarkFieldEditConflict(row.Id, smatchet::json_safe::DumpLossy(ctx)); }, tally);
    BackendAuditTrail::AppendResult("offline_field_edit_conflict", FieldEditAuditSource::Current(), row.IssueKey,
                                    auditOp, true, std::string(), auditData);
    return FieldEditConflictOutcome::Suspend;
}

bool OfflineQueueService::ServerHoldsQueuedValue(const PendingFieldEditRecord& row, const nlohmann::json& fieldsPayload,
                                                 const CachedTicket& fresh) const {
    // A field the re-read does not name is unknown, not blank, and a rich value holds more than the text shows.
    const auto theirs = fresh.fieldValues.find(row.FieldId);
    if (theirs == fresh.fieldValues.end() || !fresh.GetFieldRichValue(row.FieldId).empty()) {
        return false;
    }
    std::string mine;
    // The schema is the row's own site's or none: another site's field of the same id can be of another kind.
    const std::shared_ptr<const TrackerField> field =
        FindCatalogField(deps_.TrackerForQueuedRow(row.BackendKey), row.FieldId);
    return TrackerFieldPayloadPure::TryReadQueuedPlainValue(row.FieldId, field.get(), fieldsPayload, mine) &&
           OfflineFieldConflictPolicy::SameFieldValue(mine, theirs->second);
}

bool OfflineQueueService::SentValueArrived(const PendingFieldEditRecord& row, const nlohmann::json& fieldsPayload,
                                           const CachedTicket& fresh) const {
    const auto theirs = fresh.fieldValues.find(row.FieldId);
    if (!row.HasSentDisplayValue || theirs == fresh.fieldValues.end()) {
        return false;
    }
    return OfflineFieldConflictPolicy::SameFieldValue(row.SentDisplayValue, theirs->second) ||
           SameListInAnyOrder(fieldsPayload, row.FieldId, row.SentDisplayValue, theirs->second) ||
           SameFormattedText(fieldsPayload, row.FieldId, fresh);
}

OfflineQueueService::FieldEditConflictOutcome
OfflineQueueService::ResolveFieldEditScalarConflict(const PendingFieldEditRecord& row, const std::string& shownBase,
                                                    const nlohmann::json& fieldsPayload, const CachedTicket& fresh,
                                                    ISyncCache* cache, FieldEditReplayTally& tally) {
    const std::string& fid = row.FieldId;
    const std::string theirs = fresh.GetFieldValue(fid);
    // Presence-aware: a captured BLANK base is a real reference, so blank→non-blank is a move.
    if (!OfflineFieldConflictPolicy::ServerMovedFromCapturedBase(row.HasOriginalValue, row.OriginalValue, theirs) ||
        SameListInAnyOrder(fieldsPayload, fid, row.OriginalValue, theirs)) {
        return FieldEditConflictOutcome::Proceed; // server unchanged → replay the queued value.
    }
    if (SentValueArrived(row, fieldsPayload, fresh)) {
        return FieldEditConflictOutcome::AlreadyApplied;
    }
    if (ServerHoldsQueuedValue(row, fieldsPayload, fresh)) {
        LOG_INFO("TickOfflineFieldEdits: the tracker already holds the queued value issue=%s field=%s — no conflict",
                 row.IssueKey.c_str(), fid.c_str());
        return FieldEditConflictOutcome::Proceed; // both sides made the same change → nothing to ask.
    }
    const std::shared_ptr<const TrackerField> catalogField =
        FindCatalogField(deps_.TrackerForQueuedRow(row.BackendKey), fid);
    // "mine" is the queued value in readable form, or absent. The pre-edit value never stands in for it: the user
    // would read it as their edit, and send it back (#3291).
    std::string mine;
    const bool mineKnown =
        TrackerFieldPayloadPure::TryDescribeQueuedFieldValueReadable(fid, catalogField.get(), fieldsPayload, mine);
    LOG_WARN("TickOfflineFieldEdits: scalar conflict issue=%s field=%s — suspending replay pending user resolution",
             row.IssueKey.c_str(), fid.c_str());
    nlohmann::json ctx;
    ctx["kind"] = "scalar";
    ctx["base"] = shownBase;
    ctx["mineKnown"] = mineKnown;
    if (mineKnown) {
        ctx["mine"] = mine;
    }
    ctx["theirs"] = theirs;
    ctx["fieldId"] = fid;
    DescribeLongTextConflict(fieldsPayload, fresh, ctx);
    // The resolver's hint and rejection text depend on what the field takes, and a Jira sprint is a custom field
    // whose id does not say so (#2513). The queued sprint payload shape needs no loaded catalog, and the catalog
    // check covers a sprint field queued in another shape. Other fields carry no kind member at all.
    std::string queuedSprintId;
    if (TrackerFieldPayloadPure::TryParseSprintAddPayload(fieldsPayload, queuedSprintId) ||
        (catalogField && TrackerFieldPayloadPure::IsSprintField(*catalogField))) {
        ctx["fieldKind"] = "sprint";
    }
    const std::string auditOp = BackendAuditTrail::MakeOperationId("offline-field-conflict");
    const nlohmann::json auditData{{"pending_field_edit_id", row.Id}, {"field_id", fid}, {"kind", ctx["kind"]}};
    BackendAuditTrail::AppendBegin("offline_field_edit_conflict", FieldEditAuditSource::Current(), row.IssueKey,
                                   auditOp, auditData);
    RunFieldEditCacheMutation(
        "mark_field_edit_conflict_scalar", row.Id,
        [&]() { cache->MarkFieldEditConflict(row.Id, smatchet::json_safe::DumpLossy(ctx)); }, tally);
    BackendAuditTrail::AppendResult("offline_field_edit_conflict", FieldEditAuditSource::Current(), row.IssueKey,
                                    auditOp, true, std::string(), auditData);
    return FieldEditConflictOutcome::Suspend;
}

OfflineQueueService::FieldEditConflictOutcome
OfflineQueueService::ResolveFieldEditThreeWayMerge(const PendingFieldEditRecord& row, nlohmann::json& fieldsPayload,
                                                   const CachedTicket& fresh, ISyncCache* cache,
                                                   FieldEditReplayTally& tally) {
    const std::string& fid = row.FieldId;
    std::string payloadKey = fid;
    if (!fieldsPayload.contains(fid)) {
        const std::string altKey = fid + "_html";
        if (fieldsPayload.contains(altKey))
            payloadKey = altKey;
    }
    if (!fieldsPayload.contains(payloadKey)) {
        return FieldEditConflictOutcome::Proceed;
    }

    const bool isAdf = OfflineFieldEditMergeDetail::DetectRichKindIsAdf(row.OriginalRichValue);
    const std::string theirsRich = fresh.GetFieldRichValue(fid);
    // Only an UNCHANGED server (theirs == base) skips the merge. An empty `theirsRich` that differs
    // from a non-empty base is a concurrent server clear/delete — a real change worth asking about
    // (ADR-0016: a clear IS a change), so it falls through to the 3-way merge below. When base is
    // also empty, theirs==base catches the no-op case here.
    if (theirsRich == row.OriginalRichValue) {
        return FieldEditConflictOutcome::Proceed; // server unchanged → replay the queued value.
    }

    const std::string baseMd = OfflineFieldEditMergeDetail::RichToMarkdown(row.OriginalRichValue);
    const std::string theirsMd = OfflineFieldEditMergeDetail::RichToMarkdown(theirsRich);
    const std::string mineMd = OfflineFieldEditMergeDetail::MineValueToMarkdown(fieldsPayload[payloadKey]);

    // An answer without the field says nothing about it: only a field that is there and empty is a cleared one.
    if (row.HasSentDisplayValue && fresh.fieldValues.count(fid) != 0 &&
        OfflineFieldConflictPolicy::TrimWhitespace(mineMd) == OfflineFieldConflictPolicy::TrimWhitespace(theirsMd)) {
        return FieldEditConflictOutcome::AlreadyApplied;
    }

    const TextMerge::MergeResult merged = TextMerge::ThreeWayMerge(baseMd, mineMd, theirsMd);
    const bool suspended =
        ApplyOrRecordMergeResult(row, fieldsPayload, payloadKey, isAdf, merged, baseMd, mineMd, theirsMd, cache, tally);
    return suspended ? FieldEditConflictOutcome::Suspend : FieldEditConflictOutcome::Proceed;
}

bool OfflineQueueService::ApplyOrRecordMergeResult(const PendingFieldEditRecord& row, nlohmann::json& fieldsPayload,
                                                   const std::string& payloadKey, bool isAdf,
                                                   const TextMerge::MergeResult& merged, const std::string& baseMd,
                                                   const std::string& mineMd, const std::string& theirsMd,
                                                   ISyncCache* cache, FieldEditReplayTally& tally) {
    if (merged.IsClean) {
        if (isAdf) {
            fieldsPayload[payloadKey] = MarkdownConvert::MarkdownToAdf(merged.Text);
        } else {
            fieldsPayload[payloadKey] = MarkdownConvert::MarkdownToHtml(merged.Text);
        }
        LOG_INFO("TickOfflineFieldEdits: 3-way merge clean for issue=%s field=%s", row.IssueKey.c_str(),
                 row.FieldId.c_str());
        return false;
    }
    LOG_WARN("TickOfflineFieldEdits: 3-way merge conflict for issue=%s field=%s — "
             "suspending replay pending user resolution",
             row.IssueKey.c_str(), row.FieldId.c_str());
    // `kind:"text"` selects the rich modal branch; `richKind` (orthogonal) drives reconversion.
    const nlohmann::json ctx = {{"kind", "text"},     {"base", baseMd},         {"mine", mineMd},
                                {"theirs", theirsMd}, {"fieldId", row.FieldId}, {"richKind", isAdf ? "adf" : "html"}};
    const std::string auditOp = BackendAuditTrail::MakeOperationId("offline-field-conflict");
    const nlohmann::json auditData{{"pending_field_edit_id", row.Id}, {"field_id", row.FieldId}, {"kind", "text"}};
    BackendAuditTrail::AppendBegin("offline_field_edit_conflict", FieldEditAuditSource::Current(), row.IssueKey,
                                   auditOp, auditData);
    RunFieldEditCacheMutation(
        "mark_field_edit_conflict", row.Id,
        [&]() { cache->MarkFieldEditConflict(row.Id, smatchet::json_safe::DumpLossy(ctx)); }, tally);
    BackendAuditTrail::AppendResult("offline_field_edit_conflict", FieldEditAuditSource::Current(), row.IssueKey,
                                    auditOp, true, std::string(), auditData);
    return true;
}

bool OfflineQueueService::HoldFieldEditForOtherSite(const PendingFieldEditRecord& row, ISyncCache& cache,
                                                    FieldEditReplayTally& tally) {
    const std::string hold = smatchet::cache_keys::QueuedWriteHoldReason(ConfigManager::Load(), row.BackendKey,
                                                                         row.QueuedAccount, row.FieldId);
    if (hold.empty()) {
        return false;
    }
    LeaveFieldEditQueued(row, cache, hold, tally);
    return true;
}

void OfflineQueueService::LeaveFieldEditQueued(const PendingFieldEditRecord& row, ISyncCache& cache,
                                               const std::string& why, FieldEditReplayTally& tally) {
    tally.Held = true;
    LOG_INFO("OfflineQueueService: field edit id=%lld left queued: %s", static_cast<long long>(row.Id), why.c_str());
    if (row.LastError != why) {
        (void)RunFieldEditCacheMutation(
            "hold_pending_field_edit", row.Id, [&]() { cache.UpdatePendingFieldEdit(row.Id, row.Attempts, why); },
            tally);
    }
}

void OfflineQueueService::ReplayOneFieldEdit(const PendingFieldEditRecord& row, ISyncCache* cache,
                                             ITrackerIssueReader* reader, ITrackerIssueMutations* mutations,
                                             IOfflineQueueDeps& depsRef, FieldEditReplayTally& tally) {
    const int kMaxReplayAttempts = OfflineQueueReplayPolicy::kMaxReplayAttempts;
    LOG_TRACE("cache.queue: field edit replay id=%lld issue=%s field=%s attempts=%d", static_cast<long long>(row.Id),
              row.IssueKey.c_str(), row.FieldId.c_str(), row.Attempts);
    if (OfflineQueueReplayPolicy::ShouldArchive(row.Attempts)) {
        char detailBuf[384];
        std::snprintf(detailBuf, sizeof(detailBuf),
                      "Queued offline field edit id %lld already at attempts=%d (max=%d).",
                      static_cast<long long>(row.Id), row.Attempts, kMaxReplayAttempts);
        const std::string terminal =
            FormatOfflineQueueTerminalLine("offline_field_replay", "max_attempt_gate", "max_attempts", detailBuf);
        if (RunFieldEditCacheMutation(
                "archive_pending_field_edit", row.Id,
                [&]() { cache->ArchivePendingFieldEdit(row.Id, "max_attempts", terminal); }, tally)) {
            ++tally.Archived;
        } else {
            ++tally.Failures;
        }
        return;
    }

    if (HoldFieldEditForOtherSite(row, *cache, tally)) {
        return;
    }

    nlohmann::json fieldsPayload;
    {
        std::string parseErr;
        fieldsPayload = smatchet::json_safe::ParseBounded(row.FieldsPayloadJson, parseErr);
        if (!parseErr.empty()) {
            const std::string terminal =
                FormatOfflineQueueTerminalLine("offline_field_replay", "parse_payload", "malformed_json", parseErr);
            if (RunFieldEditCacheMutation(
                    "archive_pending_field_edit_malformed", row.Id,
                    [&]() { cache->ArchivePendingFieldEdit(row.Id, "malformed_json", terminal); }, tally)) {
                ++tally.Archived;
            } else {
                ++tally.Failures;
            }
            return;
        }
    }

    tally.RanUpdate = true;

    const FieldEditConflictOutcome conflict = EvaluateFieldEditConflict(row, fieldsPayload, cache, reader, tally);
    if (conflict == FieldEditConflictOutcome::Held) {
        return; // no attempt spent
    }
    if (conflict == FieldEditConflictOutcome::Suspend) {
        // A rich, scalar, or unverified conflict was recorded — the row stays suspended for the
        // user to resolve before it replays.
        ++tally.Failures;
        return;
    }
    if (conflict == FieldEditConflictOutcome::RetryTransient) {
        // Transient re-fetch failure on a based row, below the cap: bump attempts, retry next tick.
        const int nextAttempts = row.Attempts + 1;
        (void)RunFieldEditCacheMutation(
            "update_pending_field_edit_refetch_retry", row.Id,
            [&]() { cache->UpdatePendingFieldEdit(row.Id, nextAttempts, "conflict re-fetch unavailable (transient)"); },
            tally);
        ++tally.Failures;
        return;
    }

    if (!BeginFieldEditSend(row, *cache, tally)) {
        return;
    }
    ScopeExit endSend([this, &row]() {
        std::lock_guard<std::mutex> gate(fieldEditSendMutex_);
        sendingFieldEditIds_.erase(row.Id);
    });
    if (conflict == FieldEditConflictOutcome::AlreadyApplied) {
        FinishReplayedFieldEdit(row, *cache, true, depsRef, tally);
        return;
    }
    // Asked again: the reread can wait on a locked database, and the settings can change meanwhile.
    if (HoldFieldEditForOtherSite(row, *cache, tally)) {
        return;
    }
    // A sprint edit is queued as {"sprint_add": id} and replays through the agile API, like the live edit.
    std::string sprintId;
    const TrackerError updateErr = TrackerFieldPayloadPure::TryParseSprintAddPayload(fieldsPayload, sprintId)
                                       ? mutations->AddIssueToSprint(row.IssueKey, sprintId)
                                       : mutations->UpdateIssueFields(row.IssueKey, fieldsPayload);
    if (!updateErr.IsOk()) {
        HandleFieldEditUpdateFailure(row, cache, updateErr, tally);
        return;
    }
    FinishReplayedFieldEdit(row, *cache, false, depsRef, tally);
}

void OfflineQueueService::FinishReplayedFieldEdit(const PendingFieldEditRecord& row, ISyncCache& cache,
                                                  bool alreadyApplied, IOfflineQueueDeps& depsRef,
                                                  FieldEditReplayTally& tally) {
    if (alreadyApplied) {
        LOG_INFO("OfflineQueueService: field edit id=%lld issue=%s field=%s reached the tracker before the app was "
                 "closed; not sent again",
                 static_cast<long long>(row.Id), row.IssueKey.c_str(), row.FieldId.c_str());
    }
    if (RunFieldEditCacheMutation(
            "delete_pending_field_edit", row.Id, [&]() { cache.DeletePendingFieldEdit(row.Id); }, tally)) {
        ++tally.Successes;
        if (!MayHaveQueuedFieldEdit(row.BackendKey, row.IssueKey,
                                    row.FieldId)) { // else the shown value is not this one
            depsRef.NoteFieldEditSent(row.BackendKey, row.IssueKey, row.FieldId);
        }
        depsRef.NoteTrackerAnswered(row.BackendKey);
        BackendAuditTrail::AppendResult("offline_replay_field_edit", "offline_field_replay", row.IssueKey,
                                        std::to_string(row.Id), true, std::string(),
                                        nlohmann::json{{"pending_field_edit_id", row.Id},
                                                       {"field_id", row.FieldId},
                                                       {"already_applied", alreadyApplied}});
    } else {
        ++tally.Failures;
    }
}

bool OfflineQueueService::BeginFieldEditSend(const PendingFieldEditRecord& row, ISyncCache& cache,
                                             FieldEditReplayTally& tally) {
    std::lock_guard<std::mutex> gate(fieldEditSendMutex_);
    // Held from the click on: the worker that takes the row out of the table may not have run yet.
    const smatchet::sync::QueuedRowDiscards* const discards = deps_.QueuedDiscards();
    if (heldFieldEdits_.IsHeld(cache, row.Id)) {
        return false; // written since the pass read the table: its edit is still in this process's memory
    }
    if (discards != nullptr && discards->IsHeld(SyncQueue::FieldEdits, row.Id)) {
        LOG_INFO("OfflineQueueService: field edit id=%lld was discarded since this pass started; not sent",
                 static_cast<long long>(row.Id));
        return false;
    }
    if (sendingFieldEditIds_.count(row.Id) != 0) {
        return false; // another pass is sending it
    }
    bool unchanged = false;
    const bool read = RunFieldEditCacheMutation(
        "reread_pending_field_edit", row.Id,
        [&]() {
            const std::vector<PendingFieldEditRecord> rows = cache.LoadPendingFieldEdits();
            unchanged = std::any_of(rows.begin(), rows.end(), [&row](const PendingFieldEditRecord& now) {
                // A row that moved to another key or account meanwhile is left to that one's own pass.
                return now.Id == row.Id && !now.HasMergeConflict && now.FieldsPayloadJson == row.FieldsPayloadJson &&
                       now.BackendKey == row.BackendKey && now.QueuedAccount == row.QueuedAccount;
            });
        },
        tally);
    if (!read) {
        ++tally.Failures;
        return false;
    }
    if (!unchanged) {
        LOG_INFO("OfflineQueueService: field edit id=%lld was deleted or changed since this pass started; not sent",
                 static_cast<long long>(row.Id));
        return false;
    }
    sendingFieldEditIds_.insert(row.Id);
    return true;
}

void OfflineQueueService::HandleFieldEditUpdateFailure(const PendingFieldEditRecord& row, ISyncCache* cache,
                                                       const TrackerError& updateErr, FieldEditReplayTally& tally) {
    // N12 item 13: the mutation path returns a structured TrackerError — its kind decides
    // retryability directly; the Detail text is only for messages/audit.
    const std::string& err = updateErr.Detail;
    if (updateErr.WaitsForSetup) {
        LeaveFieldEditQueued(row, *cache, err, tally);
        return;
    }
    if (updateErr.CanRepeatQueuedWrite()) {
        deps_.RequestConnectivityProbe(row.BackendKey);
        const int nextAttempts = row.Attempts + 1;
        if (OfflineQueueReplayPolicy::ShouldArchive(nextAttempts)) {
            const std::string terminal = FormatOfflineQueueTerminalLine(
                "offline_field_replay", "transport_cap", "max_attempts", "Replay attempts exhausted: " + err);
            if (RunFieldEditCacheMutation(
                    "archive_pending_field_edit_transport_cap", row.Id,
                    [&]() {
                        cache->UpdatePendingFieldEdit(row.Id, nextAttempts, err);
                        cache->ArchivePendingFieldEdit(row.Id, "transport_cap", terminal);
                    },
                    tally)) {
                ++tally.Archived;
            } else {
                ++tally.Failures;
            }
        } else {
            (void)RunFieldEditCacheMutation(
                "update_pending_field_edit", row.Id,
                [&]() { cache->UpdatePendingFieldEdit(row.Id, nextAttempts, err); }, tally);
            ++tally.Failures;
        }
    } else {
        const std::string terminal =
            FormatOfflineQueueTerminalLine("offline_field_replay", "replay_rejected", "jira_error", err);
        if (RunFieldEditCacheMutation(
                "archive_pending_field_edit_rejected", row.Id,
                [&]() { cache->ArchivePendingFieldEdit(row.Id, "replay_rejected", terminal); }, tally)) {
            ++tally.Archived;
        } else {
            ++tally.Failures;
        }
    }
}

bool OfflineQueueService::RunCreateCacheMutation(const char* action, std::int64_t id, const std::function<void()>& fn,
                                                 CreateReplayTally& tally) {
    try {
        fn();
        return true;
    } catch (const std::exception& ex) {
        ++tally.CacheOpFailures;
        LOG_ERROR("OfflineQueueService::TickOfflineCreates %s failed id=%lld err=%s", action,
                  static_cast<long long>(id), ex.what());
        return false;
    } catch (...) {
        ++tally.CacheOpFailures;
        LOG_ERROR("OfflineQueueService::TickOfflineCreates %s failed id=%lld err=unknown exception", action,
                  static_cast<long long>(id));
        return false;
    }
}

namespace {

/// A queued create's files made ready for IssueCreatePipeline::Run.
struct ReplayAttachments {
    std::vector<std::shared_ptr<void>> Holds;                 ///< keeps each checked staged copy open
    std::vector<std::pair<std::string, std::string>> Refused; ///< files dropped from the draft -> why
    std::vector<std::string> NewStagedIds;                    ///< copies made for this replay only
};

// Points `file` at its checked staged copy and keeps that copy open in `holds`; a missing or changed copy gets no path,
// which the pipeline reports as not available. The path stored beside a staged id is never used.
void OpenCheckedCopy(IOfflineQueueDeps& deps, StagedAttachment& file, std::vector<std::shared_ptr<void>>& holds) {
    StagedUploadFile opened;
    if (deps.OpenStagedAttachment(file.StagedId, file.SizeBytes, file.Sha256, opened)) {
        file.AbsPath = opened.AbsPath;
        holds.push_back(opened.Hold);
    } else {
        file.AbsPath.clear();
    }
}

// Every file is uploaded from its checked staged copy, and a stored path is never uploaded directly: a file with no
// staged id (queued from Lua or bulk import, or before staging existed) is copied into the store first, which refuses
// links, folders, network paths and files over the size cap.
ReplayAttachments PrepareReplayAttachments(IssueDraft& draft, IOfflineQueueDeps& deps) {
    ReplayAttachments ready;
    std::vector<StagedAttachment> kept;
    const auto maxFiles = static_cast<std::size_t>(smatchet::limits::Get().AttachmentUploadMaxFiles);
    for (StagedAttachment& file : draft.StagedAttachments) {
        if (kept.size() >= maxFiles) {
            ready.Refused.emplace_back(file.AbsPath.empty() ? file.StagedId : file.AbsPath,
                                       "More than " + std::to_string(maxFiles) +
                                           " files were attached; this one was not uploaded.");
            continue;
        }
        if (file.StagedId.empty()) {
            const std::string source = file.AbsPath;
            std::string error;
            if (!deps.StageAttachmentFromPath(file, error)) {
                LOG_WARN("OfflineQueueService: an attachment ('%s') of a queued create was not uploaded: %s",
                         smatchet::attachments::SanitizeFileName(file.FileName).c_str(), error.c_str());
                ready.Refused.emplace_back(source, error);
                continue;
            }
            ready.NewStagedIds.push_back(file.StagedId);
        }
        OpenCheckedCopy(deps, file, ready.Holds);
        kept.push_back(std::move(file));
    }
    draft.StagedAttachments = std::move(kept);
    return ready;
}

void RemoveStagedCopies(IOfflineQueueDeps& deps, const std::vector<std::string>& stagedIds) {
    for (const std::string& id : stagedIds) {
        deps.RemoveStagedAttachment(id);
    }
}

// The fields a replayed create still has to store: the local database refused their row. One without a payload has
// nothing to send again.
std::size_t FieldsWithoutRow(const IssueCreateResult& result) {
    return static_cast<std::size_t>(
        std::count_if(result.FieldFailures.begin(), result.FieldFailures.end(),
                      [](const FieldStepFailure& f) { return !f.Kept && !f.FieldsPayloadJson.empty(); }));
}

// What failed, and what happens to it: without this the user would attach a waiting file a second time.
std::string ReplayedAttachmentsMessage(const IssueCreateResult& result, const CreateLeftoverOutcome& leftovers) {
    std::string text = PartialFailureSummary(result);
    if (leftovers.Queued > 0) {
        text += " Waiting in the offline queue to be sent: " + std::to_string(leftovers.Queued) + ".";
    }
    if (leftovers.Rejected > 0) {
        text += " In the failed list: " + std::to_string(leftovers.Rejected) + ".";
    }
    if (leftovers.NeedsReview > 0) {
        text += " In the offline queue, needs your review: " + std::to_string(leftovers.NeedsReview) + ".";
    }
    const std::size_t waiting = leftovers.Unsaved.size() + FieldsWithoutRow(result);
    if (waiting > 0) {
        text += " Waiting for the local database: " + std::to_string(waiting) + ".";
    }
    if (!leftovers.Lost.empty()) {
        text += " Could not be kept for a retry: " + std::to_string(leftovers.Lost.size()) + " (" +
                leftovers.Lost.front() + (leftovers.Lost.size() > 1 ? ", ...)" : ")") + ".";
    }
    return text;
}

// The issue exists, so nothing here may keep its row from being deleted: a throw would create it again.
CreateLeftoverOutcome QueueLeftoversNoThrow(IOfflineQueueDeps& deps, const std::string& backendKey,
                                            const IssueCreateResult& result) {
    try {
        return deps.QueueCreateLeftovers(backendKey, result.IssueKey, result);
    } catch (const std::exception& ex) {
        LOG_ERROR("OfflineQueueService: queueing the attachments %s did not get failed: %s", result.IssueKey.c_str(),
                  ex.what());
        CreateLeftoverOutcome lost;
        for (const AttachmentUploadLeftover& leftover : result.AttachmentLeftovers) {
            lost.Lost.push_back(smatchet::attachments::SanitizeFileName(leftover.Attachment.FileName));
        }
        return lost;
    }
}

// A create with files waits while the active Jira site (or the account on it) is not the one it was queued for (the
// pane has not synced with the new site yet). Asked again before each upload.
bool IsOffSite(const std::string& backendKey) {
    namespace keys = smatchet::cache_keys;
    return keys::IsOffActiveJiraSite(backendKey, keys::ActiveJiraSiteCacheKey(ConfigManager::Load()));
}

} // namespace

std::shared_ptr<const smatchet::sync::PendingCreateHold>
OfflineQueueService::HoldPendingCreate(const PendingCreate& row) {
    // Claimed: it was sent, or another Smatchet sends it now. The replay settles it; a draft could file it again. Asked
    // of the published view: a list on screen does not carry the claim.
    const std::shared_ptr<const OfflineQueueSnapshot> queues = Snapshot();
    const auto queued = std::find_if(queues->PendingCreates.begin(), queues->PendingCreates.end(),
                                     [&row](const PendingCreate& other) { return other.Id == row.Id; });
    const PendingCreate& newest = queued != queues->PendingCreates.end() ? *queued : row;
    return newest.ClaimedAtEpochSec == 0 ? createHolds_->TryHold(row) : nullptr;
}

bool OfflineQueueService::HoldsRowOf(const CreateHoldPtr& hold, ISyncCache* cache, const std::string& backendKey,
                                     const std::string& account) {
    if (!hold || cache == nullptr) {
        return false;
    }
    // The row may date from before Linear said whose the API key is, under another key and mark of the same user.
    const TrackerConfig cfg = ConfigManager::Load();
    const auto isHeldRow = [&](const PendingCreate& row) {
        namespace keys = smatchet::cache_keys;
        if (!hold->IsRow(row) || !(backendKey.empty() || row.BackendKey == backendKey ||
                                   keys::IsSameLinearSiteIdentified(cfg, row.BackendKey, backendKey) ||
                                   keys::IsSameLinearSiteIdentified(cfg, backendKey, row.BackendKey))) {
            return false;
        }
        const std::string rowAccount = smatchet::pendingaction::QueuedAccountOf(row.Payload);
        return account.empty() || rowAccount.empty() || keys::SameQueuedAccount(cfg, rowAccount, account);
    };
    const auto isQueued = [&]() {
        const std::vector<PendingCreate> rows = cache->LoadPendingCreates();
        return std::any_of(rows.begin(), rows.end(), isHeldRow);
    };
    if (isQueued()) {
        return true;
    }
    // Discarded with its Undo still on offer: Undo would queue the issue again next to the one its draft filed. The
    // cache's delete and archive of the row take its discarded copy.
    const std::vector<DeadPendingCreate> dead = cache->LoadDeadPendingCreates();
    const bool isDiscarded = std::any_of(dead.begin(), dead.end(), [&](const DeadPendingCreate& copy) {
        PendingCreate row;
        row.Id = copy.OriginalId;
        row.Payload = copy.Payload;
        row.BackendKey = copy.BackendKey;
        row.CreatedAtEpochSec = copy.CreatedAtEpochSec;
        return copy.TerminalReason == kDiscardedByUserReason && isHeldRow(row);
    });
    return isDiscarded || isQueued(); // an Undo between the two reads hides the row from both
}

std::string OfflineQueueService::WhyReplacedRowBlocksCreate(const CreateHoldPtr& hold, ISyncCache* cache) const {
    if (!hold || cache == nullptr) {
        return std::string();
    }
    try {
        const std::vector<PendingCreate> rows = cache->LoadPendingCreates();
        const bool claimed = std::any_of(rows.begin(), rows.end(), [&hold](const PendingCreate& row) {
            return hold->IsRow(row) && row.ClaimedAtEpochSec != 0;
        });
        return claimed ? "Another Smatchet is sending the queued create this draft was opened from, or was cut off "
                         "while it did. Nothing was sent. Close this draft and check the offline queue."
                       : std::string();
    } catch (const std::exception& ex) {
        LOG_WARN("OfflineQueueService: could not check whether queued create id=%lld is being sent: %s",
                 static_cast<long long>(hold->PendingId()), ex.what());
        return "The offline queue could not be read, and this draft replaces a queued create in it. Nothing was sent. "
               "Try again.";
    }
}

bool OfflineQueueService::DeleteReplacedRow(const CreateHoldPtr& hold, ISyncCache* cache, const std::string& backendKey,
                                            const std::string& account) {
    if (!hold) {
        return false;
    }
    const std::int64_t id = hold->PendingId();
    try {
        if (!HoldsRowOf(hold, cache, backendKey, account)) {
            return false;
        }
        cache->DeletePendingCreate(id);
        LOG_INFO("OfflineQueueService: queued create id=%lld replaced by the draft opened from it",
                 static_cast<long long>(id));
        BackendAuditTrail::AppendResult("offline_queue_delete", "ui", std::string(), std::to_string(id), true,
                                        std::string(),
                                        nlohmann::json{{"pending_create_id", id}, {"reason", "replaced_by_draft"}});
        return true;
    } catch (const std::exception& ex) {
        createHolds_->HoldForGood(id); // its issue exists: sending the row as well would file it twice
        LOG_ERROR("OfflineQueueService: queued create id=%lld could not be deleted after its draft was filed: %s",
                  static_cast<long long>(id), ex.what());
        return false;
    }
}

void OfflineQueueService::DropReplacedCreate(const CreateHoldPtr& hold, ISyncCache* cache,
                                             const std::string& backendKey, const std::string& account) {
    if (DeleteReplacedRow(hold, cache, backendKey, account)) {
        RefreshSnapshotAsync(true);
    }
}

void OfflineQueueService::DropReplacedCreateAsync(const CreateHoldPtr& hold, const std::shared_ptr<ISyncCache>& cache,
                                                  const std::string& backendKey, const std::string& account) {
    if (!hold) {
        return;
    }
    try {
        // Unrun (the shutdown came first): the row must still go, or the next launch would send it next to its draft.
        const std::shared_ptr<smatchet::LaunchClaim> claim =
            std::make_shared<smatchet::LaunchClaim>([this, hold, cache, backendKey, account]() {
                (void)DeleteReplacedRow(hold, cache.get(), backendKey, account);
            });
        deps_.LaunchBackgroundTask([this, claim, hold, cache, backendKey, account]() {
            /* PILLAR2_WORKER_ONLY */ // est-latency: 5ms, one read of the queued creates and one delete
            if (claim->TakeForRun()) {
                DropReplacedCreate(hold, cache.get(), backendKey, account);
            }
        });
    } catch (const std::exception& ex) {
        LOG_WARN("OfflineQueueService: no worker to delete a replaced create: %s", ex.what()); // the claim deleted it
    }
}

void OfflineQueueService::ArchiveReplacedCreate(const IssueDraft& draft, ISyncCache* cache,
                                                const std::string& backendKey, const std::string& error) {
    if (!draft.ReplacesPending) {
        return;
    }
    const std::int64_t id = draft.ReplacesPending->PendingId();
    try {
        if (!HoldsRowOf(draft.ReplacesPending, cache, backendKey, draft.QueuedAccount)) {
            return;
        }
        cache->ArchivePendingCreate(id, kAmbiguousCreateReason,
                                    FormatOfflineQueueTerminalLine("draft_create", "issue_create",
                                                                   kAmbiguousCreateReason,
                                                                   std::string(kAmbiguousCreateHint) + " " + error));
        RefreshSnapshotAsync(true);
    } catch (const std::exception& ex) {
        createHolds_->HoldForGood(id); // the issue may exist already
        LOG_ERROR("OfflineQueueService: queued create id=%lld could not be archived after its draft's create: %s",
                  static_cast<long long>(id), ex.what());
    }
}

std::vector<std::string> OfflineQueueService::StagedIdsOf(const IssueDraft& draft) {
    std::vector<std::string> ids;
    for (const StagedAttachment& file : draft.StagedAttachments) {
        if (!file.StagedId.empty()) {
            ids.push_back(file.StagedId);
        }
    }
    return ids;
}

IssueCreateResult OfflineQueueService::RunLiveCreate(ITrackerIssueMutations& mutations, ISyncCache* cache,
                                                     const std::string& backendKey, const IssueDraft& draft,
                                                     const RequiredFieldSet& required,
                                                     const std::vector<TrackerField>& catalog,
                                                     smatchet::staging::StagedCopyLeases::Lease submitted) {
    // Nothing is sent: the draft still owns its files.
    const auto refuse = [&submitted](std::string why) {
        IssueCreateResult refused;
        refused.Error = std::move(why);
        refused.StagedLease = std::move(submitted);
        return refused;
    };
    // The files would be held and queued for `backendKey` while the user already works on another site, so the create
    // is refused before anything is sent.
    if (!draft.StagedAttachments.empty() && IsOffSite(backendKey)) {
        return refuse("The Jira site changed after this draft was opened. Wait for the grid to load the new site, "
                      "then create it again.");
    }
    // The cache is withdrawn while it is repaired or recreated. The queued row this draft replaces could not be deleted
    // then, and the replay would file the issue a second time.
    if (draft.ReplacesPending && cache == nullptr) {
        return refuse("The local database is being rebuilt, and this draft replaces a queued create in it. Nothing was "
                      "sent. Wait a moment, then create it again.");
    }
    const std::string blocked = WhyReplacedRowBlocksCreate(draft.ReplacesPending, cache);
    if (!blocked.empty()) {
        return refuse(blocked);
    }
    smatchet::staging::StagedCopyLeases::Lease lease = deps_.StagedLeases().Acquire(StagedIdsOf(draft));
    submitted.reset(); // after its own: the files are leased all the time, and only once when the copies go
    IssueDraft sending = draft;
    std::vector<std::shared_ptr<void>> holds; // each checked copy stays open until the uploads are over
    const bool uploads = mutations.SupportsAttachments();
    for (StagedAttachment& file : sending.StagedAttachments) {
        if (file.StagedId.empty()) {
            continue;
        }
        if (uploads) {
            OpenCheckedCopy(deps_, file, holds);
        } else {
            file.AbsPath.clear(); // never the stored path; the pipeline reports each file
        }
    }
    // A file is held, and queued under this site, once the active
    // Jira site is no longer the one the create was made for.
    IssueCreateResult result = IssueCreatePipeline::Run(mutations, cache, backendKey, sending, required, catalog,
                                                        [&backendKey]() { return !IsOffSite(backendKey); });
    holds.clear();
    if (!result.Ok) {
        if (IsAmbiguousCreateFailure(result)) {
            ArchiveReplacedCreate(draft, cache, backendKey, result.Error);
        }
        result.StagedLease = std::move(lease); // the draft, or the row it is queued as, still owns its files
        return result;
    }
    KeepFieldFailures(backendKey, draft.QueuedAccount, nullptr, result);
    if (!result.AttachmentLeftovers.empty()) {
        const CreateLeftoverOutcome leftovers = QueueLeftoversNoThrow(deps_, backendKey, result);
        result.AttachmentsQueued = leftovers.Queued;
        LOG_INFO("OfflineQueueService: %s created with %zu file(s) not uploaded: queued=%zu failed=%zu review=%zu "
                 "lost=%zu",
                 result.IssueKey.c_str(), result.AttachmentLeftovers.size(), leftovers.Queued, leftovers.Rejected,
                 leftovers.NeedsReview, leftovers.Lost.size() + leftovers.Unsaved.size());
    }
    lease.reset(); // the files the issue did not get have rows of their own now
    // After those rows exist, before the copies go: the replaced row can name the same copies.
    DropReplacedCreate(draft.ReplacesPending, cache, backendKey, draft.QueuedAccount);
    smatchet::sync::RemoveStagedCopiesNoLongerNamed(cache, deps_, result.UploadedStagedIds);
    return result;
}

void OfflineQueueService::KeepFieldFailures(const std::string& backendKey, const std::string& account,
                                            ISyncCache* failedList, IssueCreateResult& result) {
    for (FieldStepFailure& failure : result.FieldFailures) {
        // As for an edit queued by itself: also what the client held back until it can tell where the request belongs.
        const bool retryable = failure.Error.CanRepeatQueuedWrite() || failure.Error.WaitsForSetup;
        if (failure.Kept || failure.FieldsPayloadJson.empty() || (!retryable && failedList == nullptr)) {
            continue; // nothing to send again, or the caller is here to be told
        }
        try {
            if (retryable) {
                std::string error;
                if (QueueFieldEditOffline(result.IssueKey, failure.FieldId, failure.FieldsPayloadJson, error,
                                          std::string(), failure.OriginalValue, failure.HasOriginalValue, backendKey,
                                          account) > 0) {
                    failure.Kept = true;
                    ++result.FieldsQueued;
                } else {
                    LOG_WARN("OfflineQueueService: %s of %s was not queued: %s", failure.FieldId.c_str(),
                             result.IssueKey.c_str(), error.c_str());
                }
                continue;
            }
            // Both writes on one handle: after a cache recreate the id would name another row of the new file.
            const std::int64_t id = failedList->EnqueuePendingFieldEdit(
                backendKey, result.IssueKey, failure.FieldId, failure.FieldsPayloadJson, std::string(),
                failure.OriginalValue, failure.HasOriginalValue, account);
            failure.Kept = true; // also when it cannot be archived: the queue sends it, and archives it when refused
            failedList->ArchivePendingFieldEdit(
                id, "replay_rejected",
                FormatOfflineQueueTerminalLine("offline_replay", "field_step", "tracker_error", failure.Error.Detail));
            ++result.FieldsInFailedList;
            RefreshSnapshotAsync(true);
        } catch (const std::exception& ex) {
            LOG_ERROR("OfflineQueueService: keeping %s of %s failed: %s", failure.FieldId.c_str(),
                      result.IssueKey.c_str(), ex.what());
        }
    }
}

void OfflineQueueService::FinishReplayedCreate(const PendingCreate& pc, ISyncCache& cache,
                                               const std::string& backendKey, const IssueCreateResult& result,
                                               IOfflineQueueDeps& depsRef, CreateReplayTally& tally) {
    // In this order: a leftover gets its own row before the create's row, which names its copy, goes; and the uploaded
    // copies go last, because a row that could not be deleted is replayed and needs them.
    const CreateLeftoverOutcome leftovers = QueueLeftoversNoThrow(depsRef, backendKey, result);
    const bool deleted = SettleSentCreate(pc, cache, result, leftovers.Unsaved, depsRef, tally);
    if (HasPartialFailure(result)) {
        depsRef.NotifyReplayedCreateAttachmentFailures(result.IssueKey, ReplayedAttachmentsMessage(result, leftovers));
    }
    depsRef.NoteTrackerAnswered(backendKey);
    // The issue exists whether or not its row could be deleted, so it is recorded here, once. One that was only updated
    // is not new to its pane, and may be outside the pane's view.
    IssueDraft sent;
    std::string parseErr;
    if (!IssueDraftHelpers::FromJson(pc.Payload, sent, parseErr) || IssueDraftHelpers::UpdatedIssueKey(sent).empty()) {
        tally.CreatedKeys.push_back(result.IssueKey);
    }
    nlohmann::json detail =
        nlohmann::json{{"pending_create_id", pc.Id}, {"attempts_before", pc.Attempts}, {"queue_row_removed", deleted}};
    if (!result.AttachmentFailures.empty()) {
        detail["attachment_failures"] = result.AttachmentFailures.size();
        detail["attachment_failure_summary"] = AttachmentFailureSummary(result);
    }
    if (!result.FieldFailures.empty()) {
        detail["field_failures"] = result.FieldFailures.size();
        detail["fields_queued"] = result.FieldsQueued;
        // Every one: the message names the first only, and one without a payload has no queue row.
        nlohmann::json failed = nlohmann::json::array();
        for (const FieldStepFailure& failure : result.FieldFailures) {
            nlohmann::json entry = nlohmann::json::object();
            entry["field"] = failure.FieldName;
            entry["value"] = failure.ShownValue;
            entry["error"] = failure.Error.Detail;
            failed.push_back(std::move(entry));
        }
        detail["failed_fields"] = std::move(failed);
    }
    BackendAuditTrail::AppendResult("offline_replay_create", "offline_replay", result.IssueKey, std::to_string(pc.Id),
                                    true, std::string(), detail);
}

bool OfflineQueueService::SettleSentCreate(const PendingCreate& pc, ISyncCache& cache, const IssueCreateResult& result,
                                           const std::vector<std::size_t>& unsaved, IOfflineQueueDeps& depsRef,
                                           CreateReplayTally& tally) {
    // Held for a later pass, with only the files that still have no row: each file is queued once. A field says itself
    // whether it has one.
    const std::shared_ptr<IssueCreateResult> held = std::make_shared<IssueCreateResult>(result);
    held->AttachmentLeftovers.clear();
    for (const std::size_t i : unsaved) {
        held->AttachmentLeftovers.push_back(result.AttachmentLeftovers.at(i));
    }
    KeepCreateResult(pc.Id, held);
    if (!unsaved.empty() || FieldsWithoutRow(result) > 0) {
        ++tally.Failures;
        return false;
    }
    return DeleteSentCreate(pc, cache, *held, depsRef, tally);
}

bool OfflineQueueService::DeleteSentCreate(const PendingCreate& pc, ISyncCache& cache, const IssueCreateResult& result,
                                           IOfflineQueueDeps& depsRef, CreateReplayTally& tally) {
    if (!RunCreateCacheMutation("delete_pending_create", pc.Id, [&]() { cache.DeletePendingCreate(pc.Id); }, tally)) {
        ++tally.Failures;
        return false;
    }
    DropCreateResult(pc.Id);
    smatchet::sync::RemoveStagedCopiesNoLongerNamed(&cache, depsRef, result.UploadedStagedIds);
    ++tally.Successes;
    return true;
}

bool OfflineQueueService::SettleClaimedCreate(const PendingCreate& pc, ISyncCache& cache, const std::string& backendKey,
                                              IOfflineQueueDeps& depsRef, CreateReplayTally& tally) {
    if (pc.ClaimedAtEpochSec == 0) {
        // Not a row this service sent: after a cache recreate, a new row can reuse an old row's id.
        DropCreateResult(pc.Id);
        return false;
    }
    const std::shared_ptr<const IssueCreateResult> held = pc.ClaimIsOwn ? UnsavedCreateResult(pc.Id) : nullptr;
    if (held) {
        IssueCreateResult result = *held;
        tally.RanCreate = true; // retry soon: the row waits for the database, not for the user
        LOG_INFO("OfflineQueueService: create id=%lld was already sent (%s); storing its outcome again",
                 static_cast<long long>(pc.Id), result.Ok ? result.IssueKey.c_str() : "not created");
        if (result.Ok) {
            KeepFieldFailures(backendKey, smatchet::pendingaction::QueuedAccountOf(pc.Payload), &cache, result);
            const CreateLeftoverOutcome leftovers = result.AttachmentLeftovers.empty()
                                                        ? CreateLeftoverOutcome()
                                                        : QueueLeftoversNoThrow(depsRef, backendKey, result);
            (void)SettleSentCreate(pc, cache, result, leftovers.Unsaved, depsRef, tally);
        } else {
            RecordFailedCreate(pc, cache, result, tally);
        }
        return true;
    }
    IssueDraft draft;
    std::string parseErr;
    const bool readable = IssueDraftHelpers::FromJson(pc.Payload, draft, parseErr);
    if (!pc.ClaimIsOwn) {
        const std::size_t files = readable ? draft.StagedAttachments.size() : 0u;
        const auto nowSec =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        if (OfflineQueueReplayPolicy::CreateClaimMayStillRun(nowSec, pc.ClaimedAtEpochSec, files)) {
            LOG_INFO("OfflineQueueService: create id=%lld is being sent by another Smatchet, or was cut off a moment "
                     "ago; left alone",
                     static_cast<long long>(pc.Id));
            tally.LeftToOtherRun = true;
            return true;
        }
    }
    IssueCreateResult interrupted;
    // An update sets the same field values again (at worst a file it had uploaded is attached twice). Taken for a
    // create it could only be resent as a new issue.
    interrupted.ReplayMayDuplicate = !readable || IssueDraftHelpers::UpdatedIssueKey(draft).empty();
    interrupted.Error = "Smatchet stopped before the result of this create was saved.";
    tally.RanCreate = true;
    RecordFailedCreate(pc, cache, interrupted, tally);
    return true;
}

void OfflineQueueService::RecordFailedCreate(const PendingCreate& pc, ISyncCache& cache,
                                             const IssueCreateResult& result, CreateReplayTally& tally) {
    deps_.RequestConnectivityProbe(pc.BackendKey);
    const int kMaxReplayAttempts = OfflineQueueReplayPolicy::kMaxReplayAttempts;
    const int nextAttempts = pc.Attempts + 1;
    // A create that may have been applied (its response lost) is never resent blind: it goes to the
    // failed list for the user to check against the tracker and restore if it was not created.
    const bool ambiguousCreate = IsAmbiguousCreateFailure(result);
    if (ambiguousCreate || OfflineQueueReplayPolicy::ShouldArchive(nextAttempts)) {
        const char* reason = ambiguousCreate ? kAmbiguousCreateReason : "max_attempts";
        std::string trackerPart =
            result.Error.empty() ? std::string("Create pipeline returned failure with empty error on final attempt.")
                                 : std::string("Create pipeline error: ") + result.Error;
        char headBuf[224];
        std::snprintf(headBuf, sizeof(headBuf), "Offline replay attempts went from %d to %d (cap=%d). ", pc.Attempts,
                      nextAttempts, kMaxReplayAttempts);
        const std::string terminalError = FormatOfflineQueueTerminalLine(
            "offline_replay", "issue_create", reason,
            (ambiguousCreate ? std::string(kAmbiguousCreateHint) + " " : std::string(headBuf)) + trackerPart);
        const bool archivedOk = RunCreateCacheMutation(
            "archive_pending_create", pc.Id,
            [&]() {
                cache.UpdatePendingCreate(pc.Id, nextAttempts, terminalError);
                cache.ArchivePendingCreate(pc.Id, reason, terminalError);
            },
            tally);
        if (archivedOk) {
            DropCreateResult(pc.Id);
            ++tally.Archived;
            BackendAuditTrail::AppendResult(
                "offline_dead_letter", "offline_replay", std::string(), std::to_string(pc.Id), true, std::string(),
                nlohmann::json{{"pending_create_id", pc.Id}, {"reason", reason}, {"error", result.Error}});
        } else {
            ++tally.Failures;
        }
        return;
    }
    if (RunCreateCacheMutation(
            "release_pending_create", pc.Id, [&]() { cache.ReleasePendingCreate(pc.Id, nextAttempts, result.Error); },
            tally)) {
        DropCreateResult(pc.Id);
    }
    BackendAuditTrail::AppendResult(
        "offline_replay_create", "offline_replay", std::string(), std::to_string(pc.Id), false, result.Error,
        nlohmann::json{
            {"pending_create_id", pc.Id}, {"attempts_before", pc.Attempts}, {"attempts_after", nextAttempts}});
    ++tally.Failures;
}

bool OfflineQueueService::HoldCreate(const PendingCreate& pc, const IssueDraft& draft, ISyncCache& cache,
                                     const std::string& backendKey, bool claimed, CreateReplayTally& tally) {
    const std::string hold = smatchet::cache_keys::DraftHoldReason(ConfigManager::Load(), backendKey, draft);
    if (hold.empty()) {
        return false;
    }
    LeaveCreateQueued(pc, cache, hold, claimed, tally);
    return true;
}

void OfflineQueueService::LeaveCreateQueued(const PendingCreate& pc, ISyncCache& cache, const std::string& why,
                                            bool claimed, CreateReplayTally& tally) {
    tally.Held = true;
    LOG_INFO("OfflineQueueService: create id=%lld left queued: %s", static_cast<long long>(pc.Id), why.c_str());
    if (claimed) {
        ReleaseUnsentClaim(pc, cache, why, tally);
    } else if (pc.LastError != why) {
        (void)RunCreateCacheMutation(
            "hold_pending_create", pc.Id, [&]() { cache.UpdatePendingCreate(pc.Id, pc.Attempts, why); }, tally);
    }
}

void OfflineQueueService::ReleaseUnsentClaim(const PendingCreate& pc, ISyncCache& cache, const std::string& why,
                                             CreateReplayTally& tally) {
    IssueCreateResult notSent;
    notSent.Error = why;
    // Until the claim is released: a claim without an outcome would count as a send that was cut off.
    KeepCreateResult(pc.Id, std::make_shared<const IssueCreateResult>(std::move(notSent)));
    if (RunCreateCacheMutation(
            "release_pending_create", pc.Id, [&]() { cache.ReleasePendingCreate(pc.Id, pc.Attempts, why); }, tally)) {
        DropCreateResult(pc.Id);
    }
}

bool OfflineQueueService::DropDiscardedCreate(const PendingCreate& pc, ISyncCache& cache, IOfflineQueueDeps& depsRef,
                                              CreateReplayTally& tally) {
    const smatchet::sync::QueuedRowDiscards* const discards = depsRef.QueuedDiscards();
    if (discards == nullptr || !discards->IsHeld(SyncQueue::Creates, pc.Id)) {
        return false;
    }
    LOG_INFO("OfflineQueueService: create id=%lld was discarded since this pass started; not sent",
             static_cast<long long>(pc.Id));
    ReleaseUnsentClaim(pc, cache, pc.LastError, tally);
    return true;
}

void OfflineQueueService::ReplayOneCreate(const PendingCreate& pc, ISyncCache* cache,
                                          const LatchedReplayBackend& target, IOfflineQueueDeps& depsRef,
                                          CreateReplayTally& tally) {
    ITrackerIssueMutations* const mutations = target.Mutations.get();
    const std::string& backendKey = target.CacheKey;
    const int kMaxReplayAttempts = OfflineQueueReplayPolicy::kMaxReplayAttempts;
    LOG_TRACE("cache.queue: create replay id=%lld key='%s' attempts=%d", static_cast<long long>(pc.Id),
              backendKey.c_str(), pc.Attempts);
    const auto archivePending = [&](const std::string& reason, const std::string& terminalError) -> bool {
        return RunCreateCacheMutation(
            "archive_pending_create", pc.Id, [&]() { cache->ArchivePendingCreate(pc.Id, reason, terminalError); },
            tally);
    };

    if (SettleClaimedCreate(pc, *cache, backendKey, depsRef, tally)) {
        return;
    }
    if (OfflineQueueReplayPolicy::ShouldArchive(pc.Attempts)) {
        char detailBuf[384];
        std::snprintf(detailBuf, sizeof(detailBuf),
                      "Queued offline create id %lld already at attempts=%d (max=%d). "
                      "Offline replay did not call Jira create; entry moved to Failed offline creates.",
                      static_cast<long long>(pc.Id), pc.Attempts, kMaxReplayAttempts);
        const std::string terminal =
            FormatOfflineQueueTerminalLine("offline_replay", "max_attempt_gate", "max_attempts", detailBuf);
        if (archivePending("max_attempts", terminal)) {
            ++tally.Archived;
            BackendAuditTrail::AppendResult("offline_dead_letter", "offline_replay", std::string(),
                                            std::to_string(pc.Id), true, std::string(),
                                            nlohmann::json{{"pending_create_id", pc.Id}, {"reason", "max_attempts"}});
        } else {
            ++tally.Failures;
        }
        return;
    }
    IssueDraft draft;
    std::string parseErr;
    if (!IssueDraftHelpers::FromJson(pc.Payload, draft, parseErr)) {
        LOG_WARN("OfflineQueueService: archiving malformed pending_create id=%lld err=%s",
                 static_cast<long long>(pc.Id), parseErr.c_str());
        const std::string terminal =
            FormatOfflineQueueTerminalLine("offline_replay", "parse_payload", "malformed_payload",
                                           std::string("IssueDraft JSON parse failed: ") + parseErr);
        if (archivePending("malformed_payload", terminal)) {
            ++tally.Archived;
            BackendAuditTrail::AppendResult(
                "offline_dead_letter", "offline_replay", std::string(), std::to_string(pc.Id), true, std::string(),
                nlohmann::json{{"pending_create_id", pc.Id}, {"reason", "malformed_payload"}, {"error", parseErr}});
        } else {
            ++tally.Failures;
        }
        return;
    }
    if (HoldCreate(pc, draft, *cache, backendKey, /*claimed=*/false, tally)) {
        return;
    }
    if (!draft.StagedAttachments.empty() && IsOffSite(backendKey)) {
        LOG_INFO("OfflineQueueService: create id=%lld has files for another Jira site; left queued",
                 static_cast<long long>(pc.Id));
        tally.Held = true;
        return;
    }
    RequiredFieldSet required = IssueDraftHelpers::RequiredFieldsOf(*target.IssueTypes, draft.ProjectKey,
                                                                    draft.IssueTypeId, draft.IssueTypeName);
    required.RequiresIssueType = mutations->RequiresIssueType();
    tally.RanCreate = true;
    // `backendKey` is the key CAPTURED at work-capture time (issue #1081) — the key the rows
    // were queued + filtered against. A write-time deps re-read here raced a mid-replay
    // backend swap and seeded the old backend's row under the new backend's namespace.
    // A tracker without attachments gets none: the pipeline reports each file, so nothing is copied or opened for it.
    const bool hadFiles = !draft.StagedAttachments.empty(); // before any is refused and dropped from the draft
    ReplayAttachments files =
        mutations->SupportsAttachments() ? PrepareReplayAttachments(draft, depsRef) : ReplayAttachments();
    // Copying can outlast a site switch, a discard or a quit. A quit cancels the copy, which is no refusal: the row
    // keeps the file.
    if (hadFiles && (depsRef.IsShuttingDown() || IsOffSite(backendKey) ||
                     !smatchet::sync::IsStillQueued(*cache, depsRef.QueuedDiscards(), SyncQueue::Creates, pc.Id))) {
        files.Holds.clear();
        RemoveStagedCopies(depsRef, files.NewStagedIds);
        return;
    }
    // Claimed on disk before the request goes out, so no later pass, restart or second Smatchet sends it again. When
    // the claim cannot be stored the outcome could not be either: nothing is sent, and the row waits.
    bool claimed = false;
    const bool claimStored = RunCreateCacheMutation(
        "claim_pending_create", pc.Id, [&]() { claimed = cache->ClaimPendingCreate(pc.Id); }, tally);
    // Asked again: the claim can wait on a locked database. The user can discard the row meanwhile, or change the
    // settings.
    if (!claimed || DropDiscardedCreate(pc, *cache, depsRef, tally) ||
        HoldCreate(pc, draft, *cache, backendKey, /*claimed=*/true, tally)) {
        files.Holds.clear();
        RemoveStagedCopies(depsRef, files.NewStagedIds);
        tally.Failures += claimStored ? 0 : 1;
        return;
    }
    {
        std::lock_guard<std::mutex> lock(createSendMutex_);
        sendingCreateIds_.insert(pc.Id);
    }
    ScopeExit endSend([this, &pc]() {
        std::lock_guard<std::mutex> lock(createSendMutex_);
        sendingCreateIds_.erase(pc.Id);
    });
    IssueCreateResult result = IssueCreatePipeline::Run(*mutations, cache, backendKey, draft, required, *target.Fields,
                                                        [&backendKey]() { return !IsOffSite(backendKey); });
    files.Holds.clear(); // the uploads are over; the store may delete the copies
    KeepCreateResult(pc.Id, std::make_shared<const IssueCreateResult>(result)); // until the write below has stored it
    if (result.Ok) {
        result.AttachmentFailures.insert(result.AttachmentFailures.end(), files.Refused.begin(), files.Refused.end());
        KeepFieldFailures(backendKey, draft.QueuedAccount, cache, result);
        FinishReplayedCreate(pc, *cache, backendKey, result, depsRef, tally);
        return;
    }
    RemoveStagedCopies(depsRef, files.NewStagedIds); // the next attempt copies them again
    if (result.ErrorWaits) {
        LeaveCreateQueued(pc, *cache, result.Error, /*claimed=*/true, tally);
        return;
    }
    RecordFailedCreate(pc, *cache, result, tally);
}

bool OfflineQueueService::ReplayCreateUnlessHeld(const PendingCreate& pc, ISyncCache* cache,
                                                 const LatchedReplayBackend& target, CreateReplayTally& tally) {
    const std::string lane = ReplaySchedule::LaneOf(target.CacheKey);
    if (!createHolds_->TryTake(lane, pc.Id)) {
        return false; // open as a draft, which replaces the row or gives it back
    }
    const int settledBefore = tally.Successes + tally.Archived;
    ReplayOneCreate(pc, cache, target, deps_, tally);
    // A sent create whose outcome is not stored yet stays taken: a draft of it would file the issue again (#2892).
    if (tally.Successes + tally.Archived == settledBefore && !UnsavedCreateResult(pc.Id)) {
        createHolds_->GiveBack(lane, pc.Id);
    }
    return true;
}

std::chrono::seconds OfflineQueueService::NextCreatePassDelay(const CreateReplayTally& tally, bool hadRows,
                                                              bool leftToDraft) {
    // A row left to its draft can be sent as soon as the draft closes, so it never causes the long wait.
    const bool onlyWaited = hadRows && (!leftToDraft || tally.LeftToOtherRun);
    return std::chrono::seconds(OfflineQueueReplayPolicy::CreateReplayDelaySec(
        onlyWaited, tally.RanCreate, tally.LeftToOtherRun, (tally.Failures > 0 || tally.Held) && tally.Successes == 0));
}

std::shared_ptr<const IssueCreateResult> OfflineQueueService::UnsavedCreateResult(std::int64_t id) const {
    std::lock_guard<std::mutex> lock(createSendMutex_);
    const auto found = unsavedCreateResults_.find(id);
    return found != unsavedCreateResults_.end() ? found->second : nullptr;
}

void OfflineQueueService::KeepCreateResult(std::int64_t id, std::shared_ptr<const IssueCreateResult> result) {
    std::lock_guard<std::mutex> lock(createSendMutex_);
    unsavedCreateResults_[id] = std::move(result);
}

void OfflineQueueService::DropCreateResult(std::int64_t id) {
    std::lock_guard<std::mutex> lock(createSendMutex_);
    unsavedCreateResults_.erase(id);
}

void OfflineQueueService::TickOfflineCreates() {
    // The view is loaded whatever the gates below say: the status bar and the queue panel read it too.
    if (!EnsureSnapshotLoaded()) {
        return;
    }
    if (Snapshot()->PendingCreates.empty()) {
        return;
    }
    for (const LatchedReplayBackend& target : deps_.LatchReplayTargets()) {
        StartCreatePass(target);
    }
}

void OfflineQueueService::StartCreatePass(const LatchedReplayBackend& latched) {
    // Key + client + generation come from ONE latch at work-capture time (issues #1081, #2871): a site switch between
    // separate reads would create these issues on the other site. The captured key is passed through ReplayOneCreate
    // into IssueCreatePipeline::Run so a successful create seeds the cache under the backend the rows were QUEUED
    // against — a write-time CacheBackendKey() re-read after a mid-replay swap landed Jira rows in the GitHub namespace
    // (proven TOCTOU). The generation gates the refresh of the pane after the pass.
    const std::string& capturedBackendKey = latched.CacheKey;
    // Pillar 2: decided from the published view — no worker and no SQLite while nothing is queued here.
    if (!HasReplayableRow(Snapshot()->PendingCreates, capturedBackendKey,
                          [this](const PendingCreate& row) { return !createHolds_->IsHeld(row.Id); })) {
        return;
    }
    const ReplayGate gate = deps_.AskReplayGate(capturedBackendKey);
    if (gate == ReplayGate::Wait || IsReplayPaused(capturedBackendKey)) {
        return;
    }
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    // A strong handle (debt 2026-06-07): captured into the background task so
    // a live backend swap / pane-context retirement mid-replay cannot dangle it. A backend with
    // no mutations support has nothing to replay against.
    // The catalog and the issue types come from the same latch: the focused pane can show another tracker by the time a
    // row is sent.
    if (!cache || !latched.CanCreate()) {
        return;
    }
    const std::shared_ptr<ReplayPass> pass =
        createSchedule_->TryBegin(capturedBackendKey, ConfigManager::ChangeCount());
    if (!pass) {
        return;
    }

    IOfflineQueueDeps& depsRef = deps_;
    try {
        LaunchReplayPass(deps_, [this, &depsRef, pass, gate, cache, latched]() {
            const std::uint64_t settingsAtStart = ConfigManager::ChangeCount(); // read before any row looks at them
            CreateReplayTally tally;
            // On every exit, a throw included, or the queue would never be sent again. The view is republished first,
            // so the next tick decides from what this pass left.
            ScopeExit endPass([this, &tally, settingsAtStart, cache, pass]() {
                PublishSnapshot(*cache);
                if (tally.Held && tally.Failures == 0) { // a failed send keeps its backoff
                    pass->HeldAtSettings(settingsAtStart);
                }
                pass->End();
            });

            if (gate == ReplayGate::CheckFirst && !depsRef.CheckTargetAnswers(latched)) {
                pass->NextIn(std::chrono::seconds(0)); // the gate says when to ask again
                return;
            }
            // Before the load: a row whose draft goes from here on is not taken.
            createHolds_->BeginPass(ReplaySchedule::LaneOf(latched.CacheKey));
            std::vector<PendingCreate> pending;
            try {
                pending = cache->LoadPendingCreates();
            } catch (const std::exception& ex) {
                LOG_ERROR("OfflineQueueService::TickOfflineCreates load failed: %s", ex.what());
                return;
            }
            // Backend-scoped replay (multi-grid Slice 1c): only rows queued against THIS context's
            // backend are replayed; other backends' rows stay queued for their own context.
            FilterRowsToReplayBackendKey(pending, latched.CacheKey, "TickOfflineCreates");

            bool leftToDraft = false;
            for (const auto& pc : pending) {
                if (depsRef.IsShuttingDown()) {
                    break; // the rows stay queued, with no attempt spent
                }
                if (!smatchet::sync::IsStillQueued(*cache, depsRef.QueuedDiscards(), SyncQueue::Creates, pc.Id)) {
                    continue; // discarded since this pass read the queue
                }
                if (!ReplayCreateUnlessHeld(pc, cache.get(), latched, tally)) {
                    leftToDraft = true;
                }
            }
            if (tally.Successes > 0 || !tally.CreatedKeys.empty()) {
                // To the pane this pass ran for, wherever the focus is now. It checks that pane's generation, so rows
                // of the site it left never reach the site it switched to (issue #1081); they stay cached.
                depsRef.ShowCreatedIssues(latched, tally.CreatedKeys);
            }
            if (tally.Successes > 0 || tally.Failures > 0 || tally.Archived > 0 || tally.CacheOpFailures > 0) {
                LOG_INFO("OfflineQueueService: offline replay finished successes=%d failures=%d archived=%d "
                         "cache_op_failures=%d",
                         tally.Successes, tally.Failures, tally.Archived, tally.CacheOpFailures);
            }
            pass->NextIn(NextCreatePassDelay(tally, !pending.empty(), leftToDraft));
        });
    } catch (const std::exception& ex) {
        LOG_WARN("OfflineQueueService: could not start a create replay pass: %s", ex.what());
    }
}
