#pragma once

// LocalRefreshGatePure - the ordering gate for a pane's reads of the local cache. A refresh reads the whole
// namespace on a worker and swaps it into the pane; two refreshes in flight (an offline replay, a queued save, the
// sync.refresh_local command) can finish in the other order than they started, and the older read would then
// replace the newer one's rows. Header-only, C++14, no platform headers.
//
// A single-ticket save no longer re-reads the namespace: it applies the saved row to the roster in memory and records
// it here, so a wholesale read that STARTED before the save landed cannot put the older row back (see
// RecordSavedRow / OverlayNewerSavedRows).

#include "CachedTicketTypes.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace sync {

class LocalRefreshGate {
  public:
    /// Takes the next ticket. Call BEFORE the cache read starts: the ticket orders the reads by start time.
    std::uint64_t Begin() { return issued_.fetch_add(1) + 1; }

    /// True when the read holding `ticket` may replace the roster wholesale: no read that started later has landed
    /// yet. Call under the roster's lock, in the same scope as the replace.
    /// A successful claim also drops the saved-row records older than the claiming read: that read started after them,
    /// so it already reads the rows they stand for.
    bool ClaimWholesale(std::uint64_t ticket) {
        if (ticket < applied_) {
            return false;
        }
        applied_ = ticket;
        savedRows_.erase(std::remove_if(savedRows_.begin(), savedRows_.end(),
                                        [ticket](const SavedRow& r) { return r.Ticket < ticket; }),
                         savedRows_.end());
        return true;
    }

    /// Most saved-row records kept at once; past it the oldest is dropped (the next refresh converges).
    static constexpr std::size_t kMaxSavedRowOverlay = 64;

    /// Records `row`, just saved and applied to the roster, under the ticket `ticket` (taken from Begin() in the same
    /// roster-lock scope as the apply). `generation` and `backendKey` tag the namespace the row belongs to. A newer
    /// record for the same id and namespace replaces the older one. Call under the roster's lock.
    void RecordSavedRow(std::uint64_t ticket, std::uint64_t generation, const std::string& backendKey,
                        const CachedTicket& row) {
        for (std::size_t i = 0; i < savedRows_.size(); ++i) {
            const SavedRow& r = savedRows_[i];
            if (r.Generation == generation && r.BackendKey == backendKey && r.Row.id == row.id) {
                // Re-saved: it becomes the newest record, so the cap below evicts a truly older one first.
                savedRows_.erase(savedRows_.begin() + static_cast<std::ptrdiff_t>(i));
                break;
            }
        }
        if (savedRows_.size() >= kMaxSavedRowOverlay) {
            savedRows_.erase(savedRows_.begin());
        }
        SavedRow rec;
        rec.Ticket = ticket;
        rec.Generation = generation;
        rec.BackendKey = backendKey;
        rec.Row = row;
        savedRows_.push_back(std::move(rec));
    }

    /// Puts the rows saved AFTER the read `readTicket` started on top of `active` (that read's rows, about to replace
    /// the roster): a row already there is replaced, one that is not is appended. Only records of the namespace the
    /// read came from count (`currentGeneration`, `readKey`). Returns whether `active` changed. Call under the
    /// roster's lock, after a successful ClaimWholesale.
    bool OverlayNewerSavedRows(std::vector<CachedTicket>& active, std::uint64_t readTicket,
                               std::uint64_t currentGeneration, const std::string& readKey) const {
        bool changed = false;
        for (const SavedRow& r : savedRows_) {
            if (r.Ticket <= readTicket || r.Generation != currentGeneration || r.BackendKey != readKey) {
                continue;
            }
            const auto it = std::find_if(active.begin(), active.end(),
                                         [&r](const CachedTicket& row) { return row.id == r.Row.id; });
            if (it != active.end()) {
                *it = r.Row;
            } else {
                active.push_back(r.Row);
            }
            changed = true;
        }
        return changed;
    }

    /// Forgets every record (a backend swap or a retirement moved the pane's namespace). Call under the roster's lock.
    void ClearSavedRows() { savedRows_.clear(); }

    /// Records held now (tests).
    std::size_t SavedRowCount() const { return savedRows_.size(); }

  private:
    struct SavedRow {
        std::uint64_t Ticket = 0;
        std::uint64_t Generation = 0;
        std::string BackendKey;
        CachedTicket Row;
    };

    std::atomic<std::uint64_t> issued_{0};
    std::uint64_t applied_ = 0;       // guarded by the caller's roster lock
    std::vector<SavedRow> savedRows_; // guarded by the caller's roster lock
};

/// A refresh that lost the race still owes the roster the row its caller just saved (`admitId`): copies that row from
/// `read` into `active` when the newer read left it out. Returns whether the roster changed.
inline bool AdmitRowIfMissing(std::vector<CachedTicket>& active, const std::vector<CachedTicket>& read,
                              const std::string& admitId) {
    if (admitId.empty()) {
        return false;
    }
    for (const CachedTicket& row : active) {
        if (row.id == admitId) {
            return false;
        }
    }
    for (const CachedTicket& row : read) {
        if (row.id == admitId) {
            active.push_back(row);
            return true;
        }
    }
    return false;
}

} // namespace sync
} // namespace smatchet
