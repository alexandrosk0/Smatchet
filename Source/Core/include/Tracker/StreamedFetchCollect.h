#pragma once

// Helpers around a streamed issue fetch, shared by the tracker clients: collecting every batch into one
// vector (the non-streaming entry points), the keys of a fetched list, and posting a mapped page to the caller's batch
// callback.

#include "ITrackerIssueReader.h"
#include "Logger.h"

#include <cstddef>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace tracker {

/// Runs a streamed fetch to its end and returns every ticket it emitted, in order. `runFetch(onBatch, neverCancel)`
/// starts the fetch and keeps its summary or loop result itself; it may hand the fetch a cancel callback of its own.
template <typename RunFetch> std::vector<CachedTicket> CollectStreamedTickets(RunFetch&& runFetch) {
    std::vector<CachedTicket> tickets;
    const ITrackerIssueReader::BatchCallback onBatch = [&tickets](std::vector<CachedTicket>&& batch) {
        tickets.insert(tickets.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
    };
    const ITrackerIssueReader::CancelCallback neverCancel = []() { return false; };
    std::forward<RunFetch>(runFetch)(onBatch, neverCancel);
    return tickets;
}

/// ITrackerIssueReader::FetchIssues by way of `reader`'s own stream, run to its end or until `shouldCancel`.
inline std::vector<CachedTicket> FetchThroughStream(ITrackerIssueReader& reader, bool* outFullSyncCompleted,
                                                    const TrackerConfig* configOverride,
                                                    const ViewsStore* viewsOverride, std::string* outFetchError,
                                                    std::string* outWarning, TrackerError* outFetchErrorStructured,
                                                    const ITrackerIssueReader::CancelCallback& shouldCancel = nullptr) {
    TrackerIssueFetchSummary summary;
    std::vector<CachedTicket> tickets = CollectStreamedTickets(
        [&](const ITrackerIssueReader::BatchCallback& onBatch, const ITrackerIssueReader::CancelCallback& neverCancel) {
            summary = reader.FetchIssuesStreamed(onBatch, shouldCancel ? shouldCancel : neverCancel, configOverride,
                                                 viewsOverride);
        });
    if (outFullSyncCompleted) {
        *outFullSyncCompleted = summary.FullSyncCompleted;
    }
    if (outFetchError) {
        *outFetchError = summary.FetchError;
    }
    if (outWarning) {
        *outWarning = summary.Warning;
    }
    if (outFetchErrorStructured) {
        *outFetchErrorStructured = summary.Error;
    }
    return tickets;
}

/// The key of every row of `rows`, in order, or its error.
inline Result<std::vector<std::string>, TrackerError> KeysOfRows(Result<std::vector<CachedTicket>, TrackerError> rows) {
    using KeysResult = Result<std::vector<std::string>, TrackerError>;
    if (!rows) {
        return KeysResult::Err(rows.error());
    }
    std::vector<std::string> keys;
    keys.reserve(rows.value().size());
    for (CachedTicket& row : rows.value()) {
        keys.push_back(std::move(row.id));
    }
    return KeysResult::Ok(std::move(keys));
}

/// Base for a reader whose real fetch is FetchIssuesStreamed: FetchIssues runs that stream to its end.
class StreamedIssueReader : public ITrackerIssueReader {
  public:
    std::vector<CachedTicket> FetchIssues(bool* outFullSyncCompleted = nullptr,
                                          const TrackerConfig* configOverride = nullptr,
                                          const ViewsStore* viewsOverride = nullptr,
                                          std::string* outFetchError = nullptr, std::string* outWarning = nullptr,
                                          TrackerError* outFetchErrorStructured = nullptr) override {
        return FetchThroughStream(*this, outFullSyncCompleted, configOverride, viewsOverride, outFetchError, outWarning,
                                  outFetchErrorStructured);
    }

    /// Pure again: the interface's default streams through FetchIssues, which would recurse into this class.
    TrackerIssueFetchSummary FetchIssuesStreamed(const BatchCallback& onBatch, const CancelCallback& shouldCancel,
                                                 const TrackerConfig* configOverride = nullptr,
                                                 const ViewsStore* viewsOverride = nullptr) override = 0;
};

/// Posts the mapped pages of one streamed fetch to its batch callback and counts them for the summary.
/// Holds references to the callbacks: it lives inside the FetchIssuesStreamed call that owns them.
class StreamedPageEmitter {
  public:
    StreamedPageEmitter(const char* clientName, const ITrackerIssueReader::BatchCallback& onBatch,
                        const ITrackerIssueReader::CancelCallback& shouldCancel)
        : clientName_(clientName), onBatch_(onBatch), shouldCancel_(shouldCancel) {}

    /// Counts `page`, then posts a copy of it after `amend(ticket)` ran on each row. An empty page and a
    /// cancelled fetch post nothing. The fetchers hand out const pages, so the copy is what makes the batch
    /// movable; a page holds at most 100 tickets.
    template <typename Amend> void Emit(const std::vector<CachedTicket>& page, bool isLast, Amend&& amend) {
        ++pageCount_;
        ticketCount_ += page.size();
        LOG_INFO("%s::FetchIssuesStreamed: emitting page #%zu size=%zu isLast=%d", clientName_, pageCount_, page.size(),
                 isLast ? 1 : 0);
        if (!onBatch_ || page.empty() || (shouldCancel_ && shouldCancel_())) {
            return;
        }
        std::vector<CachedTicket> batch = page;
        for (CachedTicket& ticket : batch) {
            amend(ticket);
        }
        onBatch_(std::move(batch));
    }

    /// Emit for a backend with nothing to add to the rows.
    void Emit(const std::vector<CachedTicket>& page, bool isLast) {
        Emit(page, isLast, [](CachedTicket&) {});
    }

    /// Fills the emitted count into `summary` (the fetcher filled the rest) and logs the end of the fetch.
    void Finish(TrackerIssueFetchSummary& summary) const {
        summary.FetchedCount = ticketCount_;
        LOG_INFO("%s::FetchIssuesStreamed: done pages=%zu total=%zu fullSync=%d err='%s'", clientName_, pageCount_,
                 ticketCount_, summary.FullSyncCompleted ? 1 : 0, summary.FetchError.c_str());
    }

  private:
    const char* clientName_;
    const ITrackerIssueReader::BatchCallback& onBatch_;
    const ITrackerIssueReader::CancelCallback& shouldCancel_;
    std::size_t pageCount_ = 0;
    std::size_t ticketCount_ = 0;
};

} // namespace tracker
} // namespace smatchet
