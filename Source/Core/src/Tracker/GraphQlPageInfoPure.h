// The connection a GraphQL answer carries and its `pageInfo`, read the same way for every GraphQL tracker. Pure; the
// body is the tracker's, so a missing or mistyped member leaves its output as it was.

#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace smatchet {
namespace tracker {

/// `data.<name>` of an answer, or null when it is not an object. Points into `answer`.
inline const nlohmann::json* FindGraphQlConnection(const nlohmann::json& answer, const char* name) {
    const nlohmann::json::const_iterator data = answer.is_object() ? answer.find("data") : answer.end();
    if (!answer.is_object() || data == answer.end() || !data->is_object()) {
        return nullptr;
    }
    const nlohmann::json::const_iterator connection = data->find(name);
    return connection != data->end() && connection->is_object() ? &*connection : nullptr;
}

inline void ReadGraphQlPageInfo(const nlohmann::json& connection, bool& outHasNext, std::string& outEndCursor) {
    const nlohmann::json::const_iterator info = connection.find("pageInfo");
    if (info == connection.end() || !info->is_object()) {
        return;
    }
    const nlohmann::json::const_iterator next = info->find("hasNextPage");
    if (next != info->end() && next->is_boolean()) {
        outHasNext = next->get<bool>();
    }
    const nlohmann::json::const_iterator cursor = info->find("endCursor");
    if (cursor != info->end() && cursor->is_string()) {
        outEndCursor = cursor->get<std::string>();
    }
}

} // namespace tracker
} // namespace smatchet
