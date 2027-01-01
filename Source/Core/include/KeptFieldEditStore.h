#pragma once

// The offline-queue rows of field edits that stay in memory, because they are being sent or wait behind one that is.
// The grid writes them before the app is suspended and removes them once the edits have their results. Worker-safe.
// A view of AppController's field-edit and offline-queue services: it holds no state of its own.

#include <cstdint>
#include <string>

class AppController;
struct FieldEditCommitRequest;
struct KeptFieldEdit;
struct PendingFieldEditRecord;

class KeptFieldEditStore {
  public:
    explicit KeptFieldEditStore(AppController& app) : app_(app) {}

    /// The row for `req` (FieldEditPipelineService::PrepareKeptEdit).
    KeptFieldEdit Prepare(const FieldEditCommitRequest& req) const;
    /// Writes the row (OfflineQueueService::KeepFieldEditRow) and returns the ticket the other two take, 0 on failure.
    std::int64_t Keep(const PendingFieldEditRecord& row, std::string& outError) const;
    void Settle(std::int64_t ticket) const;
    void TakePlaceOfQueued(std::int64_t ticket, std::int64_t queuedId) const;

  private:
    AppController& app_;
};
