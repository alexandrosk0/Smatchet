#pragma once

// The table `create_issue` gives a script for a live create (docs/guides/lua.md). Header-only, so tests/Lua covers it
// without the binding TU.

#include "Tracker/IssueCreatePipeline.h"

#include <sol/sol.hpp>

#include <cstddef>

namespace smatchet {
namespace lua {

inline void FillIssueCreateResultTable(sol::state_view sv, const IssueCreateResult& r, sol::table& result) {
    result["ok"] = r.Ok;
    if (!r.IssueKey.empty()) {
        result["issue_key"] = r.IssueKey;
    }
    result["error"] = r.Error;
    if (!r.MissingFieldIds.empty()) {
        sol::table miss = sv.create_table();
        std::size_t i = 1;
        for (const auto& id : r.MissingFieldIds) {
            miss[i++] = id;
        }
        result["missing_field_ids"] = miss;
    }
    if (!r.AttachmentFailures.empty()) {
        sol::table af = sv.create_table();
        std::size_t i = 1;
        for (const auto& p : r.AttachmentFailures) {
            sol::table row = sv.create_table();
            row["path"] = p.first;
            row["reason"] = p.second;
            af[i++] = row;
        }
        result["attachment_failures"] = af;
    }
    if (!r.FieldFailures.empty()) {
        sol::table failures = sv.create_table();
        std::size_t i = 1;
        for (const FieldStepFailure& failure : r.FieldFailures) {
            sol::table row = sv.create_table();
            row["field_id"] = failure.FieldId;
            row["value"] = failure.Value;
            row["reason"] = failure.Error.Detail;
            failures[i++] = row;
        }
        result["field_failures"] = failures;
        result["fields_queued"] = r.FieldsQueued;
    }
    if (r.AttachmentsQueued > 0) {
        // Of the files above, the ones the offline queue sends later: a script must not attach those again.
        result["attachments_queued"] = r.AttachmentsQueued;
    }
}

} // namespace lua
} // namespace smatchet
