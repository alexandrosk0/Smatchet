#pragma once

// Key of a recorded Lua grid cell (AppController::TryRenderCachedLuaField): the ticket, the field and the place the
// cell is drawn at. The recording depends on the cell's width and read-only state, which differ per grid pane, so two
// panes that show one ticket must not share an entry: each would replace the other's on every frame (#3143).

#include <cstddef>
#include <cstdint>
#include <string>

namespace smatchet {
namespace lua {

/// `placeId` identifies the cell's widget scope (ImGui id), which includes the pane's window.
inline std::string MakeLuaFieldCacheKey(const std::string& ticketId, const std::string& fieldId,
                                        std::uint32_t placeId) {
    std::string key;
    key.reserve(ticketId.size() + fieldId.size() + 2 + sizeof(placeId));
    key.append(ticketId);
    key.push_back('\0');
    key.append(fieldId);
    key.push_back('\0');
    for (std::size_t i = 0; i < sizeof(placeId); ++i) {
        key.push_back(static_cast<char>(static_cast<unsigned char>((placeId >> (8 * i)) & 0xffu)));
    }
    return key;
}

/// Whether `key` is an entry of `ticketId` (null: any ticket) and `fieldId` (null: any field), wherever it is drawn.
inline bool LuaFieldCacheKeyMatches(const std::string& key, const std::string* ticketId, const std::string* fieldId) {
    const std::size_t ticketEnd = key.find('\0');
    const std::size_t fieldEnd = ticketEnd == std::string::npos ? ticketEnd : key.find('\0', ticketEnd + 1);
    if (fieldEnd == std::string::npos) {
        return false;
    }
    if (ticketId != nullptr && key.compare(0, ticketEnd, *ticketId) != 0) {
        return false;
    }
    return fieldId == nullptr || key.compare(ticketEnd + 1, fieldEnd - ticketEnd - 1, *fieldId) == 0;
}

} // namespace lua
} // namespace smatchet
