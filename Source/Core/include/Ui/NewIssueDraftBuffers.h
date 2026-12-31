#pragma once

#include "DictationInsertionRouter.h"

#include <string>
#include <unordered_map>

/// Frees the edit buffers of the new-issue row. The description's is registered for dictation while it has the caret,
/// so each one leaves the router first: text that arrives before the next frame would be written into freed memory.
namespace smatchet {
namespace newissue {

using DraftEditBuffers = std::unordered_map<std::string, std::string>;

/// Drops the buffer `it` points to.
inline void EraseDraftEditBuffer(DraftEditBuffers& buffers, DraftEditBuffers::iterator it) {
    g_dictationRouter.UnregisterInputText(&it->second[0]);
    buffers.erase(it);
}

/// Drops all of them.
inline void ClearDraftEditBuffers(DraftEditBuffers& buffers) {
    for (auto& entry : buffers) {
        g_dictationRouter.UnregisterInputText(&entry.second[0]);
    }
    buffers.clear();
}

} // namespace newissue
} // namespace smatchet
