#pragma once

#include "BackendAuditTrail.h"
#include "TrackerError.h"

#include <nlohmann/json.hpp>

#include <string>

namespace smatchet {
namespace tracker {

/// Runs `post` (a `TrackerError()` that sends one comment) between the two `issue_add_comment` rows of `source`, and
/// returns its error. The audit trail keeps that there was a comment, not its text (BackendAuditTrail::RedactJson).
template <typename Post>
TrackerError PostCommentAudited(const char* source, const std::string& issueKey, const std::string& plainText,
                                const Post& post) {
    const std::string auditOp = BackendAuditTrail::MakeOperationId("comment");
    BackendAuditTrail::AppendBegin("issue_add_comment", source, issueKey, auditOp,
                                   nlohmann::json{{"comment_text", plainText}});
    const TrackerError error = post();
    BackendAuditTrail::AppendResult("issue_add_comment", source, issueKey, auditOp, error.IsOk(), error.Detail);
    return error;
}

} // namespace tracker
} // namespace smatchet
