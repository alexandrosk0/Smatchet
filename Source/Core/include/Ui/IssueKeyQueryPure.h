#pragma once

// The query that shows one issue, in the form each tracker's fetch reads. Pure and header-only; tested in
// tests/Core/GridSearchInputClassifier.test.cpp.

#include "Json/BoundedJsonParse.h"
#include "Ui/GridSearchInputClassifier.h"

#include <nlohmann/json.hpp>

#include <string>

namespace smatchet {
namespace gridsearch {

/// Jira, GitHub and Linear read `key = "<key>"`. Plane's query is a JSON object: the key goes in its `key` member, and
/// the project of `currentQuery` (the pane's query now) is kept, because Plane fetches one project at a time.
inline std::string BuildIssueKeyQuery(GridSearchBackend backend, const std::string& currentQuery,
                                      const std::string& issueKey) {
    if (backend != GridSearchBackend::Plane) {
        return "key = \"" + issueKey + "\"";
    }
    nlohmann::json query = nlohmann::json::object();
    const nlohmann::json current = json_safe::ParseBoundedOrDiscarded(currentQuery);
    if (current.is_object()) {
        for (const char* member : {"project_id", "project"}) {
            const nlohmann::json::const_iterator it = current.find(member);
            if (it != current.end() && it->is_string()) {
                query[member] = *it;
            }
        }
    }
    query["key"] = issueKey;
    // replace: a key with broken UTF-8 must not throw out of the frame.
    return query.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

} // namespace gridsearch
} // namespace smatchet
