#include "HeldRowSend.h"

#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "IssueDraft.h"
#include "Logger.h"
#include "PendingActionPolicyPure.h"
#include "StringUtil.h"
#include "Tracker/TrackerFieldPayloadPure.h"
#include "Tracker/TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <map>
#include <utility>

namespace smatchet {
namespace sync {

namespace {

// `row` as the confirmed account's. False when its payload cannot be read.
bool RowForAccount(const HeldRowSend& send, PendingRowAccount& out) {
    out.BackendKey = send.CacheKey;
    out.Payload = send.Row.Payload;
    if (send.Queue == SyncQueue::FieldEdits) {
        out.Account = send.Account;
        return true;
    }
    if (send.Queue == SyncQueue::Creates) {
        IssueDraft draft;
        std::string error;
        if (!IssueDraftHelpers::FromJson(send.Row.Payload, draft, error)) {
            return false;
        }
        draft.QueuedAccount = send.Account;
        out.Payload = IssueDraftHelpers::ToJson(draft);
    } else {
        out.Payload = pendingaction::WithQueuedAccount(send.Row.Payload, send.Account);
    }
    return AccountMarkOf(send.Queue, out) == send.Account;
}

// The issue a draft changes, found as IssueCreatePipeline::Run finds it. Empty for a new issue.
std::string IssueChangedBy(const IssueDraft& draft) {
    std::string asked = TrimCopy(draft.ExistingIssueKey);
    if (asked.empty()) {
        const auto field = draft.FieldValues.find("key");
        asked = field == draft.FieldValues.end() ? std::string() : TrimCopy(field->second);
    }
    std::string key = TrackerFieldPayloadPure::ExtractIssueKey(asked);
    return key.empty() ? asked : key;
}

// Whether a draft's field never reaches the tracker as a field of the issue.
bool IsDraftOnly(const IssueDraft& draft, const std::string& id, bool newIssue) {
    if (id == "project") {
        return newIssue && draft.FieldValues.at(id) == draft.ProjectKey; // the form keeps the team there as well
    }
    return id.compare(0, 2, "__") == 0 || IssueDraftHelpers::IsSpecialDraftFieldId(id) ||
           (IssueDraftHelpers::IsCreateSuppressedFieldId(id) && id != "status");
}

bool DescribeDraftField(const std::string& id, const std::string& text, const TrackerField* field, std::string& out) {
    if (id == "summary" || id == "description") {
        out = text; // never an id
        return true;
    }
    const bool several = id == "labels" || (field != nullptr && field->IsArray);
    nlohmann::json payload = nlohmann::json::object();
    if (several) {
        payload[id] = TrackerFieldPayloadPure::SplitCommaSeparatedTrimmed(text);
    } else {
        payload[id] = text;
    }
    return TrackerFieldPayloadPure::TryDescribeQueuedFieldValueReadable(id, field, payload, out);
}

} // namespace

bool DescribeDraftWrite(const std::string& payload, const std::vector<TrackerField>* catalog, DraftWrite& out) {
    IssueDraft draft;
    std::string error;
    if (!IssueDraftHelpers::FromJson(payload, draft, error)) {
        return false;
    }
    DraftWrite write;
    write.IssueKey = IssueChangedBy(draft);
    write.Team = draft.ProjectKey;
    const bool newIssue = write.IssueKey.empty();
    // Title first, description last, the others by name in between.
    std::map<std::pair<int, std::string>, std::string> lines;
    for (const auto& entry : draft.FieldValues) {
        const std::string& id = entry.first;
        if (TrimCopy(entry.second).empty() || IsDraftOnly(draft, id, newIssue)) {
            continue;
        }
        const TrackerField* field = nullptr;
        if (catalog != nullptr) {
            const auto it =
                std::find_if(catalog->begin(), catalog->end(), [&id](const TrackerField& f) { return f.Id == id; });
            field = it == catalog->end() ? nullptr : &*it;
        }
        std::string value;
        if (!DescribeDraftField(id, entry.second, field, value)) {
            return false;
        }
        const int place = id == "summary" ? 0 : (id == "description" ? 2 : 1);
        lines[std::make_pair(place, id)] = std::move(value);
    }
    if (!TrimCopy(draft.ParentKey).empty()) {
        lines[std::make_pair(1, std::string("parent"))] = draft.ParentKey;
    }
    for (const StagedAttachment& file : draft.StagedAttachments) {
        lines[std::make_pair(1, "attachment " + file.FileName)] = file.FileName;
    }
    for (const auto& line : lines) {
        const std::string& id = line.first.second;
        write.Lines.push_back((id.compare(0, 11, "attachment ") == 0 ? "attachment" : id) + ": " + line.second);
    }
    if (write.Lines.empty()) {
        return false;
    }
    out = std::move(write);
    return true;
}

std::string AccountMarkOf(SyncQueue queue, const PendingRowAccount& row) {
    if (queue == SyncQueue::FieldEdits) {
        return row.Account;
    }
    if (queue == SyncQueue::Actions) {
        return pendingaction::QueuedAccountOf(row.Payload);
    }
    IssueDraft draft;
    std::string error;
    return IssueDraftHelpers::FromJson(row.Payload, draft, error) ? draft.QueuedAccount : std::string();
}

bool OfferHeldRowSend(const TrackerConfig& cfg, HeldRowSend& send) {
    using cache_keys::QueuedHold;
    if (cache_keys::CacheBackendKeyKind(send.Row.BackendKey) != "Linear" ||
        cache_keys::ClassifyQueuedWrite(cfg, send.Row.BackendKey, AccountMarkOf(send.Queue, send.Row)) !=
            QueuedHold::UnknownAccount) {
        return false;
    }
    const std::string cacheKey = cache_keys::ResolvePaneCacheKey(cfg, "Linear");
    const std::string account = cache_keys::QueuedAccountMark(cfg, cacheKey);
    if (cache_keys::ClassifyQueuedWrite(cfg, cacheKey, account) != QueuedHold::None) {
        return false;
    }
    send.CacheKey = cacheKey;
    send.Account = account;
    return true;
}

HeldRowSendResult ApplyHeldRowSend(ISyncCache& cache, const TrackerConfig& cfg, const HeldRowSend& send) {
    HeldRowSend now = send;
    if (!OfferHeldRowSend(cfg, now) || now.CacheKey != send.CacheKey || now.Account != send.Account) {
        LOG_INFO("HeldRowSend: not sent, the account is not the confirmed one any more.");
        return HeldRowSendResult::AccountChanged;
    }
    try {
        PendingRowAccount to;
        if (!RowForAccount(send, to)) {
            LOG_WARN("HeldRowSend: queue row %lld cannot be read.", static_cast<long long>(send.Id));
            return HeldRowSendResult::Failed;
        }
        if (!cache.ReassignPendingRow(send.Queue, send.Id, send.Row, to)) {
            return HeldRowSendResult::RowChanged;
        }
    } catch (const std::exception& ex) {
        LOG_WARN("HeldRowSend: queue row %lld could not be changed: %s", static_cast<long long>(send.Id), ex.what());
        return HeldRowSendResult::Failed;
    }
    LOG_INFO("HeldRowSend: queue row %lld goes out with the current API key.", static_cast<long long>(send.Id));
    return HeldRowSendResult::Queued;
}

} // namespace sync
} // namespace smatchet
