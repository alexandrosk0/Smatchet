#include "PlaneListQuery.h"

#include "GitHubClientHelpers.h"
#include "SmatchetResult.h"

#include <algorithm>

namespace smatchet {
namespace plane {

namespace {

Result<std::int64_t, std::string> ChangedAt(const CachedTicket& row) {
    return github::ParseIso8601ToUnixSec(row.GetFieldValue("updated"));
}

// The number of rows in the whole list, or -1 when the page does not say it.
std::int64_t TotalOf(const nlohmann::json& page) {
    if (!page.is_object()) {
        return -1;
    }
    const auto total = page.find("total_count");
    return total != page.end() && total->is_number_integer() ? total->get<std::int64_t>() : -1;
}

} // namespace

void PlaneListProof::Add(const nlohmann::json& page, const std::vector<CachedTicket>& rows) {
    const std::int64_t total = TotalOf(page);
    holds_ = holds_ && (total < 0 || total_ < 0 || total == total_);
    total_ = total >= 0 ? total : total_;
    for (const CachedTicket& row : rows) {
        // By Plane's own id: it does not enforce that a number is used once.
        holds_ = ids_.insert(row.GetFieldValue("uuid")).second &&
                 holds_; // served twice, so another one may not have been served
    }
}

void NewestChangeFirst::Add(const std::vector<CachedTicket>& rows) {
    if (sinceSec_ <= 0) {
        return;
    }
    for (const CachedTicket& row : rows) {
        const Result<std::int64_t, std::string> at = ChangedAt(row);
        ordered_ = ordered_ && at && (!any_ || at.value() <= lastSec_);
        if (!ordered_) {
            return;
        }
        lastSec_ = at.value();
        any_ = true;
    }
}

bool NewestChangeFirst::IsServersOldest(const CachedTicket& row) const {
    const Result<std::int64_t, std::string> at = ChangedAt(row);
    return at && any_ && at.value() < lastSec_;
}

bool AnyWithoutNumber(const std::vector<CachedTicket>& rows) {
    return std::any_of(rows.begin(), rows.end(),
                       [](const CachedTicket& row) { return row.id == row.GetFieldValue("uuid"); });
}

void KeepChangedSince(std::vector<CachedTicket>& rows, std::int64_t sinceSec) {
    const auto isOlder = [sinceSec](const CachedTicket& row) {
        const Result<std::int64_t, std::string> at = ChangedAt(row);
        return at && at.value() < sinceSec;
    };
    rows.erase(std::remove_if(rows.begin(), rows.end(), isOlder), rows.end());
}

} // namespace plane
} // namespace smatchet
