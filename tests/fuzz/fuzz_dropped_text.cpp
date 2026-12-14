// libFuzzer driver for the pure drop helpers (DroppedTextPure.cpp). A dropped text block and a dropped entry
// list are bytes another process chose. The same input goes to DecodeUtf16TextBlock as a UTF-16 block and,
// split on '\n', to SplitDroppedEntries. Asserts: a decoded text never exceeds kMaxDroppedTextBytes, the
// link text never exceeds it, no kept path is a web link, and no byte of the link text but the separating newline
// ends a URL token. OOB / UB surface via ASan+UBSan under the
// fuzzer preset.
#include "DroppedTextPure.h"
#include "Tracker/UrlTokenBreakPure.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

void Require(bool condition) {
    if (!condition) {
        std::abort();
    }
}

bool StartsWithNoCase(const std::string& s, const char* lowerPrefix) {
    std::size_t i = 0;
    for (; lowerPrefix[i] != '\0'; ++i) {
        if (i >= s.size()) {
            return false;
        }
        char c = s[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (c != lowerPrefix[i]) {
            return false;
        }
    }
    return true;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    namespace dt = smatchet::droptext;
    if (data == nullptr) {
        return 0;
    }
    std::string decoded;
    bool truncated = false;
    if (dt::DecodeUtf16TextBlock(data, size, decoded, truncated)) {
        Require(decoded.size() <= dt::kMaxDroppedTextBytes);
    }

    std::vector<std::string> entries;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= size; ++i) {
        if (i == size || data[i] == '\n') {
            entries.emplace_back(reinterpret_cast<const char*>(data) + start, i - start);
            start = i + 1u;
        }
    }
    const dt::DroppedEntrySplit split = dt::SplitDroppedEntries(entries);
    Require(split.LinkText.size() <= dt::kMaxDroppedTextBytes);
    // Every link entry stays one URL for the link parser: nothing in it ends a token, only the '\n' between entries.
    for (const char c : split.LinkText) {
        Require(c == '\n' || !smatchet::jira_links::EndsUrlToken(c));
    }
    for (const std::string& path : split.Paths) {
        Require(!StartsWithNoCase(path, "http://") && !StartsWithNoCase(path, "https://"));
    }
    return 0;
}
