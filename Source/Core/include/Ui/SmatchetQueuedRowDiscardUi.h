#pragma once

// The offline-queue tables' "Discard": the rows go at once, and an Undo toast takes the place of a question (audit
// finding #90). The queue work itself is Sync/QueuedRowDiscards.h. UI thread only.

#include "Sync/QueuedRowDiscards.h"

#include <cstdint>
#include <vector>

namespace smatchet {
namespace ui {

/// Discard `rows` behind one Undo toast.
void DiscardQueuedRowsWithUndo(smatchet::sync::QueuedRowDiscards* discards,
                               const std::vector<smatchet::sync::QueuedRowRef>& rows);

/// "Discard my edit" in the conflict resolver (audit finding #116): the same for one field edit, in its own words.
void DiscardConflictedEditWithUndo(smatchet::sync::QueuedRowDiscards* discards, std::int64_t id);

} // namespace ui
} // namespace smatchet
