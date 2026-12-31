#ifndef SMATCHET_PERSISTENCE_AUDIT_LINE_QUEUE_PURE_H
#define SMATCHET_PERSISTENCE_AUDIT_LINE_QUEUE_PURE_H

// The audit writer's queue of serialised lines. It is bounded so a caller never waits for the disk: a line that
// arrives at a full queue pushes the oldest one out. The queue counts what it pushed out, and the writer puts
// that count in the file, so a gap in the trail is itself on record.
//
// Not synchronised: the writer holds its own mutex around every call.

#include <cstddef>
#include <deque>
#include <string>
#include <utility>

namespace BackendAuditTrail {

class AuditLineQueue {
  public:
    explicit AuditLineQueue(std::size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

    /// Adds `line` as the newest. At capacity the oldest line is dropped and counted.
    void Push(std::string line) {
        if (lines_.size() >= capacity_) {
            lines_.pop_front();
            ++dropped_;
        }
        lines_.push_back(std::move(line));
    }

    bool Empty() const { return lines_.empty(); }
    std::size_t Size() const { return lines_.size(); }

    /// Takes the oldest line. `droppedBefore` gets the number of lines dropped since the last Pop, all of them
    /// older than the returned line; the count starts again from zero. The queue must not be empty.
    std::string Pop(std::size_t& droppedBefore) {
        droppedBefore = dropped_;
        dropped_ = 0;
        std::string line = std::move(lines_.front());
        lines_.pop_front();
        return line;
    }

  private:
    std::size_t capacity_;
    std::size_t dropped_ = 0;
    std::deque<std::string> lines_;
};

/// Decides when the writer puts the dropped-event count in the file. Under a flood every popped line follows a
/// drop: a record per line would double the disk work and fill the viewer, so the count is recorded when the
/// queue has emptied, or `maxLinesBetweenRecords` lines after the first unrecorded drop at the latest. A record
/// that did not reach the file leaves its count here for the next try.
class AuditDropLedger {
  public:
    explicit AuditDropLedger(std::size_t maxLinesBetweenRecords)
        : maxLines_(maxLinesBetweenRecords == 0 ? 1 : maxLinesBetweenRecords) {}

    /// Call after each written line, with what AuditLineQueue::Pop reported for it and whether that pop left the
    /// queue empty. Returns the count to record now, or 0 for none.
    std::size_t AfterLine(std::size_t droppedBeforeLine, bool queueEmptied) {
        unrecorded_ += droppedBeforeLine;
        if (unrecorded_ == 0) {
            lines_ = 0;
            return 0;
        }
        ++lines_;
        if (!queueEmptied && lines_ < maxLines_) {
            return 0;
        }
        lines_ = 0;
        return unrecorded_;
    }

    /// Call when a record for `count` reached the file. Without it the count is offered again.
    void Recorded(std::size_t count) { unrecorded_ -= count < unrecorded_ ? count : unrecorded_; }

    std::size_t Unrecorded() const { return unrecorded_; }

  private:
    std::size_t maxLines_;
    std::size_t lines_ = 0;
    std::size_t unrecorded_ = 0;
};

} // namespace BackendAuditTrail

#endif // SMATCHET_PERSISTENCE_AUDIT_LINE_QUEUE_PURE_H
