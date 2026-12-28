#ifndef SMATCHET_PLANE_LIST_QUERY_H
#define SMATCHET_PLANE_LIST_QUERY_H

// What one read of a Plane work-item list asks for, and what its pages say about the list. Plane pages by offset: an
// issue that is created, edited or deleted between two pages moves the others, so a row can be served twice or never.

#include "CachedTicketTypes.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace smatchet {
namespace plane {

struct ListQuery {
    std::string Project;     ///< Read in place of the view's project; the view's names are then left alone.
    std::string SequenceIds; ///< Comma-joined `sequence_id__in`, for a server that knows that filter.
    /// Above 0: the issues changed last come first, and the read ends at the first one older than this.
    std::int64_t ChangedSinceSec = 0;
    bool KeysOnly = false; ///< Rows with their key and id, and nothing else.
};

/// Whether a row that is missing from the list is really not in it.
class PlaneListProof {
  public:
    void Add(const nlohmann::json& page, const std::vector<CachedTicket>& rows);
    bool Holds() const { return holds_; }

  private:
    bool holds_ = true;
    std::int64_t total_ = -1; // of the last page; -1 when no page said it
    std::unordered_set<std::string> ids_;
};

/// The rows of a read that asked for the issues changed last first.
class NewestChangeFirst {
  public:
    explicit NewestChangeFirst(std::int64_t sinceSec) : sinceSec_(sinceSec) {}

    void Add(const std::vector<CachedTicket>& rows);

    /// True once a row older than the window was served and no row was out of order. A server that ignores the order
    /// can look like this too, so ask it for the issue changed longest ago (IsServersOldest) before relying on it.
    bool PassedWindow() const { return sinceSec_ > 0 && ordered_ && any_ && lastSec_ < sinceSec_; }

    /// Whether `row`, the first one of the opposite order, was changed before every row served so far. A server that
    /// ignores the order answers with the first row of its only order, which was not.
    bool IsServersOldest(const CachedTicket& row) const;

  private:
    std::int64_t sinceSec_;
    std::int64_t lastSec_ = 0;
    bool any_ = false;
    bool ordered_ = true;
};

/// Whether the server left out the number of an issue, so that its row has Plane's id for a key.
bool AnyWithoutNumber(const std::vector<CachedTicket>& rows);

/// Drops the rows last changed before `sinceSec`. A row without a readable time stays.
void KeepChangedSince(std::vector<CachedTicket>& rows, std::int64_t sinceSec);

} // namespace plane
} // namespace smatchet

#endif // SMATCHET_PLANE_LIST_QUERY_H
