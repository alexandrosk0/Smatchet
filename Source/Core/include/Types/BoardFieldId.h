#ifndef SMATCHET_TYPES_BOARD_FIELD_ID_H
#define SMATCHET_TYPES_BOARD_FIELD_ID_H

// BoardFieldId: the ids of the fields that live on a project board (GitHub Projects) and not on the issue. They are
// read and written by requests of their own, so the cache, the offline queue and the tracker client all ask for them.

#include <string>

namespace smatchet {

/// What the id of a board field starts with. Saved in the cache and in queued edits: never change it.
constexpr char kBoardFieldPrefix[] = "pv2.";

inline bool IsBoardFieldId(const std::string& fieldId) {
    return fieldId.compare(0, sizeof(kBoardFieldPrefix) - 1, kBoardFieldPrefix) == 0;
}

} // namespace smatchet

#endif // SMATCHET_TYPES_BOARD_FIELD_ID_H
