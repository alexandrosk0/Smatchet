#pragma once

// TrackerLabelListPure — reading a tracker's own label list, page by page. The page readers take a body that already
// went through the bounded JSON parser, trust nothing about its shape and never throw; the paging loop takes the
// request as a callback, so doctest drives both without HTTP. The names only ever feed suggestions: a label that is
// missing can still be typed.

#include "SmatchetResult.h"
#include "TrackerError.h"

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace labels {

/// Most labels one list holds. A suggestion list past this length is no help, and every open editor filters it.
constexpr std::size_t kMaxListedLabels = 5000;
/// A longer name is not a label a user can pick from a list; it is skipped, as is a name with a comma (a labels value
/// is stored comma-separated).
constexpr std::size_t kMaxLabelBytes = 1024;

/// What a list is for. A list to pick from leaves out a name with a comma, a list to compare with keeps it.
enum class CommaNames { Skip, Keep };

/// One page of Jira's `GET /rest/api/3/label`: {"values": ["a", "b"], "isLast": true}. Appends the names to `out`.
/// `last` is true when the page says so or is empty. A Parse error when the body is not that shape.
TrackerError ReadJiraLabelPage(const nlohmann::json& page, std::vector<std::string>& out, bool& last);

/// One page of GitHub's `GET /repos/{owner}/{repo}/labels`: [{"name": "bug"}, ...]. `last` is true for a page with
/// fewer than `perPage` rows. Rows without a name are skipped.
TrackerError ReadGitHubLabelPage(const nlohmann::json& page, std::size_t perPage, std::vector<std::string>& out,
                                 bool& last, CommaNames commaNames = CommaNames::Skip);

using LabelListResult = Result<std::vector<std::string>, TrackerError>;

/// Reads pages 0, 1, ... until one says it is the last: `getPage(int page)` returns a page's body (a Result),
/// `readPage(body, std::vector<std::string>& out, bool& last) -> TrackerError` appends its names. A failed page fails
/// the whole list, so a partial list is never saved as the full one. A list that reaches `maxPages` or `maxLabels` is
/// cut there and still returned.
template <class GetPage, class ReadPage>
LabelListResult CollectLabelPages(int maxPages, GetPage getPage, ReadPage readPage,
                                  std::size_t maxLabels = kMaxListedLabels) {
    std::vector<std::string> names;
    bool last = false;
    for (int page = 0; page < maxPages && !last && names.size() < maxLabels; ++page) {
        const auto body = getPage(page);
        const TrackerError error = body ? readPage(body.value(), names, last) : body.error();
        if (!error.IsOk()) {
            return LabelListResult::Err(error);
        }
    }
    if (names.size() > maxLabels) {
        names.resize(maxLabels);
    }
    return LabelListResult::Ok(std::move(names));
}

} // namespace labels
} // namespace smatchet
