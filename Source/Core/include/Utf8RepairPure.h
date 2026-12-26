// Utf8RepairPure.h — makes text read from a file or a server safe to put into JSON.
// nlohmann::json::dump() throws on invalid UTF-8, so one bad byte would fail the whole request.

#ifndef SMATCHET_UTF8_REPAIR_PURE_H
#define SMATCHET_UTF8_REPAIR_PURE_H

#include "TextMatchPure.h"

#include <cstddef>
#include <string>
#include <utility>

namespace smatchet {
namespace utf8 {

/// Drops a UTF-8 sequence that a byte-count cut left unfinished at the end of `text`. Bytes that are invalid for
/// another reason are left alone.
inline void TrimPartialTail(std::string& text) {
    const std::size_t size = text.size();
    for (std::size_t back = 1; back <= 3 && back <= size; ++back) {
        const unsigned char b = static_cast<unsigned char>(text[size - back]);
        if ((b & 0xC0u) == 0x80u) {
            continue; // continuation byte: its lead byte is further left
        }
        const std::size_t need = (b >= 0xF0u) ? 4u : (b >= 0xE0u) ? 3u : (b >= 0xC0u) ? 2u : 1u;
        if (need > back) {
            text.resize(size - back);
        }
        return;
    }
}

/// `text` with every byte that is not part of a valid UTF-8 sequence replaced by U+FFFD. Valid text is returned
/// as it came, without a copy.
inline std::string ReplaceInvalid(std::string text) {
    const std::size_t size = text.size();
    std::size_t len = 0;
    std::size_t i = 0;
    while (i < size && textmatch::DecodeUtf8(text.data() + i, size - i, len) < textmatch::kInvalidByteBase) {
        i += len;
    }
    if (i == size) {
        return text;
    }
    std::string out(text, 0, i);
    out.reserve(size + 16);
    while (i < size) {
        if (textmatch::DecodeUtf8(text.data() + i, size - i, len) < textmatch::kInvalidByteBase) {
            out.append(text, i, len);
        } else {
            out.append("\xEF\xBF\xBD");
        }
        i += len;
    }
    return out;
}

} // namespace utf8
} // namespace smatchet

#endif // SMATCHET_UTF8_REPAIR_PURE_H
