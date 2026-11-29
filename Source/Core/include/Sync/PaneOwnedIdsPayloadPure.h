#pragma once

// PaneOwnedIdsPayloadPure — the `lookup_cache` kind and payload codec that persist a pane's owned id set across
// restarts (cache-hardening RP-4). A row is (backend key, kPaneOwnedIdsKind, pane id) -> {"v":1,"ids":["…",…]}:
// the ids that pane's own syncs admitted under that backend key (PaneOwnedTicketIdStore), never the change monitor's
// session-only tracked set. Both directions are capped at kMaxPaneOwnedPayloadBytes, the decode goes through the
// bounded parser and accepts only the exact shape, so a damaged or foreign row is refused instead of restored. Pure:
// no I/O, no Logger.h, never throws.

#include "Json/BoundedJsonParse.h"

#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace smatchet {
namespace paneowned {

/// The `lookup_cache` kind; the cache key is the pane id, the backend key is the namespace the ids belong to.
constexpr const char* kPaneOwnedIdsKind = "pane_owned_ids";
/// The only payload version written and read.
constexpr int kPaneOwnedIdsPayloadVersion = 1;
/// A payload above this size is neither written nor read (4 MiB, about 400 000 typical issue keys).
constexpr std::size_t kMaxPaneOwnedPayloadBytes = 4u * 1024u * 1024u;

/// `ids` as {"v":1,"ids":[…]} in `outPayload`. False (and `outPayload` empty) when an id is empty, the text cannot be
/// encoded (invalid UTF-8) or the payload would exceed kMaxPaneOwnedPayloadBytes: the caller then stores nothing.
inline bool EncodePaneOwnedIds(const std::vector<std::string>& ids, std::string& outPayload) {
    outPayload.clear();
    nlohmann::json arr = nlohmann::json::array();
    std::size_t estimate = 16;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (ids[i].empty()) {
            return false;
        }
        estimate += ids[i].size() + 3;
        if (estimate > kMaxPaneOwnedPayloadBytes) {
            return false; // stop before building a DOM the cap would refuse anyway
        }
        arr.push_back(ids[i]);
    }
    nlohmann::json root = nlohmann::json::object();
    root["v"] = kPaneOwnedIdsPayloadVersion;
    root["ids"] = std::move(arr);
    std::string text;
    try {
        text = root.dump();
    } catch (const nlohmann::json::exception&) {
        return false; // an id that is not valid UTF-8: nothing is stored for this set
    }
    if (text.size() > kMaxPaneOwnedPayloadBytes) {
        return false;
    }
    outPayload.swap(text);
    return true;
}

/// Inverse of EncodePaneOwnedIds. True only for an object with exactly the members "v" (the integer 1) and "ids" (an
/// array of non-empty strings), within kMaxPaneOwnedPayloadBytes. On false `outIds` is empty.
inline bool DecodePaneOwnedIds(const std::string& payload, std::vector<std::string>& outIds) {
    outIds.clear();
    if (payload.size() > kMaxPaneOwnedPayloadBytes) {
        return false;
    }
    std::string err;
    // The shape needs depth 2 (object -> array -> strings); the cap of 4 leaves headroom so a slightly deeper payload
    // is refused by the shape check below rather than by the parser. Every id is at least three bytes of text.
    const nlohmann::json root = json_safe::ParseBounded(payload, err, kMaxPaneOwnedPayloadBytes, /*maxDepth=*/4,
                                                        kMaxPaneOwnedPayloadBytes / 3 + 8);
    if (!err.empty() || !root.is_object() || root.size() != 2) {
        return false;
    }
    const nlohmann::json::const_iterator v = root.find("v");
    const nlohmann::json::const_iterator arr = root.find("ids");
    if (v == root.end() || arr == root.end() || !v->is_number_integer() || !arr->is_array()) {
        return false;
    }
    if (v->get<long long>() != kPaneOwnedIdsPayloadVersion) {
        return false;
    }
    std::vector<std::string> ids;
    ids.reserve(arr->size());
    for (nlohmann::json::const_iterator it = arr->begin(); it != arr->end(); ++it) {
        if (!it->is_string()) {
            return false;
        }
        std::string id = it->get<std::string>();
        if (id.empty()) {
            return false;
        }
        ids.push_back(std::move(id));
    }
    outIds.swap(ids);
    return true;
}

} // namespace paneowned
} // namespace smatchet
