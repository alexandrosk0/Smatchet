#include "PendingActionPolicyPure.h"

#include "AttachmentCachePure.h"
#include "AttachmentStagingPure.h"
#include "Json/BoundedJsonParse.h"
#include "JsonParseUtil.h"
#include "Tracker/LinearMentionPure.h"
#include "Ui/MarkdownMentionPure.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>
#include <cstddef>
#include <utility>

namespace smatchet {
namespace pendingaction {

namespace {

// A payload is one short object; anything larger was not written by this queue.
constexpr std::size_t kMaxPayloadBytes = 1024u * 1024u;

bool IsAsciiAlnum(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// CRLF → LF and surrounding whitespace trimmed: the fallback comparison for a body with no
// letters or digits (e.g. "+1" is covered by the digit; ":)" is not).
std::string TrimmedLf(const std::string& text) {
    std::string lf;
    lf.reserve(text.size());
    for (const char c : text) {
        if (c != '\r') {
            lf.push_back(c);
        }
    }
    const std::size_t first = lf.find_first_not_of(" \t\n");
    if (first == std::string::npos) {
        return std::string();
    }
    return lf.substr(first, lf.find_last_not_of(" \t\n") - first + 1);
}

constexpr const char* kQueuedAccountKey = "queuedAccount";

// Payloads carry user-typed text: replace invalid UTF-8 instead of throwing.
std::string DumpPayload(const nlohmann::json& payload) {
    return payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// The bounded parse every payload shares: true only for one JSON object.
bool ParsePayloadObject(const std::string& json, nlohmann::json& out) {
    std::string err;
    out = smatchet::json_safe::ParseBounded(json, err, kMaxPayloadBytes);
    return err.empty() && out.is_object();
}

// The WorklogAdd payload keys and the fields they carry: the one mapping both directions use.
struct WorklogField {
    const char* Key;
    std::string WorklogActionPayload::*Member;
};
const WorklogField kWorklogFields[] = {
    {"timeSpent", &WorklogActionPayload::TimeSpent},
    {"timeRemaining", &WorklogActionPayload::TimeRemaining},
    {"adjustEstimate", &WorklogActionPayload::AdjustEstimate},
    {"description", &WorklogActionPayload::Description},
    {"started", &WorklogActionPayload::Started},
};

// A non-negative integer member.
bool ReadUnsigned(const nlohmann::json& object, const char* key, std::uint64_t& out) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_unsigned()) {
        return false;
    }
    out = it->get<std::uint64_t>();
    return true;
}

// The time an action was queued; 0 when it is missing, negative or out of range, so arithmetic on it is safe.
std::int64_t ReadCreatedSec(const nlohmann::json& object) {
    std::uint64_t value = 0;
    const auto max = static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)());
    return ReadUnsigned(object, "created", value) && value <= max ? static_cast<std::int64_t>(value) : 0;
}

} // namespace

const char* StateAfterFailedSend(PendingActionKind kind, const TrackerError& error) {
    if (kind == PendingActionKind::AttachmentAdd && error.Kind == TrackerErrorKind::Cancelled) {
        // The app is closing: no one refused the file, so it goes out after the next start.
        return error.ProvablyNotApplied() ? PendingActionState::kPending : PendingActionState::kAmbiguous;
    }
    if (error.WaitsForSetup) {
        return PendingActionState::kPending;
    }
    if (!error.CanRepeatQueuedWrite()) {
        return "";
    }
    if (kind == PendingActionKind::WatchAdd || error.ProvablyNotApplied()) {
        return PendingActionState::kPending;
    }
    return PendingActionState::kAmbiguous;
}

std::int64_t SendingClaimLeaseSec(std::int64_t trackerOverallTimeoutMs) {
    constexpr std::int64_t kMinLeaseSec = 120;
    const std::int64_t seconds = trackerOverallTimeoutMs / 1000;
    const std::int64_t lease = 2 * seconds + 60;
    return lease < kMinLeaseSec ? kMinLeaseSec : (lease > kMaxSendingClaimLeaseSec ? kMaxSendingClaimLeaseSec : lease);
}

std::int64_t AttachmentClaimLeaseSec(std::int64_t uploadTimeoutMs, std::int64_t trackerOverallTimeoutMs) {
    const std::int64_t uploadSec = uploadTimeoutMs > 0 ? uploadTimeoutMs / 1000 : 0;
    return std::min<std::int64_t>(uploadSec + SendingClaimLeaseSec(trackerOverallTimeoutMs), kMaxSendingClaimLeaseSec);
}

bool IsForeignLiveClaim(const PendingActionRecord& record, std::int64_t nowSec, std::int64_t leaseSec) {
    if (record.State != PendingActionState::kSending || record.ClaimIsOwn || record.ClaimedAtEpochSec <= 0) {
        return false;
    }
    const std::int64_t age = nowSec - record.ClaimedAtEpochSec;
    return (age < 0 ? -age : age) < leaseSec;
}

const char* StateAfterFailedDedupeCheck(const TrackerError& error) {
    if (error.WaitsForSetup) {
        return PendingActionState::kAmbiguous;
    }
    switch (error.Kind) {
    case TrackerErrorKind::Auth:
    case TrackerErrorKind::NotFound:
    case TrackerErrorKind::InvalidRequest:
        return "";
    default:
        return PendingActionState::kAmbiguous;
    }
}

std::string NormalizeCommentForDedupe(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 0x80) {
            out.push_back(ch);
        } else if (IsAsciiAlnum(c)) {
            out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : ch);
        }
    }
    return out;
}

bool CommentAlreadyPosted(const std::vector<TrackerIssueComment>& fetched, const std::string& body,
                          std::int64_t queuedAtSec) {
    // A tracker gives a mention back as the person's name (Jira) or as their login (GitHub), never as the token.
    const std::string named = smatchet::ui::mention::DowngradeMentionTokens(body);
    const std::string wanted = NormalizeCommentForDedupe(named);
    // Linear's client reads a profile address back as `@name`, one typed by hand too.
    const std::string wantedAddresses = NormalizeCommentForDedupe(smatchet::linear::ProfileAddressesToNames(named));
    const std::string wantedLogins = NormalizeCommentForDedupe(
        smatchet::ui::mention::RewriteMentionTokens(body, [](const std::string& /*plainName*/, const std::string& id,
                                                             char /*next*/, std::string& out) { out += id; }));
    const std::string wantedRaw = wanted.empty() ? TrimmedLf(body) : std::string();
    if (wanted.empty() && wantedRaw.empty()) {
        return false;
    }
    for (const TrackerIssueComment& c : fetched) {
        if (c.CreatedAtSec < queuedAtSec - kCommentDedupeWindowSec) {
            continue;
        }
        if (wanted.empty()) {
            if (TrimmedLf(c.Body) == wantedRaw) {
                return true;
            }
            continue;
        }
        const std::string posted = NormalizeCommentForDedupe(c.Body);
        if (posted == wanted || (!wantedAddresses.empty() && posted == wantedAddresses) ||
            (!wantedLogins.empty() && posted == wantedLogins)) {
            return true;
        }
    }
    return false;
}

std::string BuildCommentActionPayload(const std::string& body, std::int64_t createdAtSec,
                                      const std::vector<std::string>& awaitStagedIds) {
    nlohmann::json payload = nlohmann::json::object();
    payload["body"] = body;
    payload["created"] = createdAtSec;
    if (!awaitStagedIds.empty()) {
        payload["awaitStaged"] = awaitStagedIds;
    }
    return DumpPayload(payload);
}

std::string WithQueuedAccount(const std::string& payloadJson, const std::string& mark) {
    nlohmann::json parsed;
    if (mark.empty() || !ParsePayloadObject(payloadJson, parsed)) {
        return payloadJson;
    }
    parsed[kQueuedAccountKey] = mark;
    return DumpPayload(parsed);
}

std::string QueuedAccountOf(const std::string& payloadJson) {
    nlohmann::json parsed;
    return ParsePayloadObject(payloadJson, parsed) ? JsonStringFieldOr(parsed, kQueuedAccountKey) : std::string();
}

bool ParseCommentAwaitStaged(const std::string& json, std::vector<std::string>& outIds) {
    nlohmann::json parsed;
    if (!ParsePayloadObject(json, parsed)) {
        return false;
    }
    std::vector<std::string> ids;
    const auto list = parsed.find("awaitStaged");
    if (list != parsed.end()) {
        if (!list->is_array()) {
            return false;
        }
        for (const nlohmann::json& item : *list) {
            if (!item.is_string() || !smatchet::staging::IsStagedId(item.get_ref<const std::string&>())) {
                return false;
            }
            ids.push_back(item.get<std::string>());
        }
    }
    outIds = std::move(ids);
    return true;
}

bool CommentWaitsForAttachments(const std::vector<std::string>& awaitIds,
                                const std::vector<PendingActionRecord>& liveRows, const std::string& backendKey) {
    if (awaitIds.empty()) {
        return false;
    }
    return std::any_of(liveRows.begin(), liveRows.end(), [&](const PendingActionRecord& row) {
        if (row.BackendKey != backendKey || row.Kind != PendingActionKindWire(PendingActionKind::AttachmentAdd) ||
            row.State == PendingActionState::kNeedsReview) {
            return false;
        }
        AttachmentActionPayload attachment;
        return ParseAttachmentActionPayload(row.PayloadJson, attachment) &&
               std::find(awaitIds.begin(), awaitIds.end(), attachment.StagedId) != awaitIds.end();
    });
}

// SMATCHET_DEVIATION(rule=duplication; reason=a run of json member assignments token-matches FieldCatalogCache.cpp; unrelated records, a shared helper would couple them; owner=sync; revisit=if a declarative struct-to-json helper lands)
std::string BuildAttachmentActionPayload(const AttachmentActionPayload& attachment) {
    nlohmann::json payload = nlohmann::json::object();
    payload["stagedId"] = attachment.StagedId;
    payload["fileName"] = attachment.FileName;
    payload["size"] = attachment.SizeBytes;
    payload["sha256"] = attachment.Sha256;
    payload["created"] = attachment.CreatedAtSec;
    return DumpPayload(payload);
}

bool ParseAttachmentActionPayload(const std::string& json, AttachmentActionPayload& out) {
    nlohmann::json parsed;
    if (!ParsePayloadObject(json, parsed)) {
        return false;
    }
    AttachmentActionPayload attachment;
    attachment.StagedId = JsonStringFieldOr(parsed, "stagedId");
    attachment.FileName = JsonStringFieldOr(parsed, "fileName");
    attachment.Sha256 = JsonStringFieldOr(parsed, "sha256");
    if (!smatchet::staging::IsStagedId(attachment.StagedId) || attachment.FileName.empty() ||
        !smatchet::staging::IsSha256Hex(attachment.Sha256) || !ReadUnsigned(parsed, "size", attachment.SizeBytes)) {
        return false;
    }
    attachment.CreatedAtSec = ReadCreatedSec(parsed);
    out = std::move(attachment);
    return true;
}

bool AttachmentAlreadyUploaded(const std::vector<TrackerIssueAttachment>& listed,
                               const AttachmentActionPayload& attachment) {
    const std::string wanted = smatchet::attachments::SanitizeFileName(attachment.FileName);
    return std::any_of(listed.begin(), listed.end(), [&](const TrackerIssueAttachment& a) {
        return a.SizeBytes == attachment.SizeBytes &&
               a.CreatedAtSec >= attachment.CreatedAtSec - kCommentDedupeWindowSec &&
               smatchet::attachments::SanitizeFileName(a.FileName) == wanted;
    });
}

bool ParseCommentActionPayload(const std::string& json, std::string& outBody, std::int64_t& outCreatedAtSec) {
    nlohmann::json parsed;
    if (!ParsePayloadObject(json, parsed)) {
        return false;
    }
    std::string body = JsonStringFieldOr(parsed, "body");
    if (body.empty()) {
        return false;
    }
    outBody = std::move(body);
    outCreatedAtSec = ReadCreatedSec(parsed);
    return true;
}

std::string BuildWorklogActionPayload(const WorklogActionPayload& worklog) {
    nlohmann::json payload = nlohmann::json::object();
    for (const WorklogField& field : kWorklogFields) {
        payload[field.Key] = worklog.*(field.Member);
    }
    return DumpPayload(payload);
}

bool ParseWorklogActionPayload(const std::string& json, WorklogActionPayload& out) {
    nlohmann::json parsed;
    if (!ParsePayloadObject(json, parsed)) {
        return false;
    }
    WorklogActionPayload worklog;
    for (const WorklogField& field : kWorklogFields) {
        worklog.*(field.Member) = JsonStringFieldOr(parsed, field.Key);
    }
    if (worklog.TimeSpent.empty()) {
        return false;
    }
    out = std::move(worklog);
    return true;
}

} // namespace pendingaction
} // namespace smatchet
