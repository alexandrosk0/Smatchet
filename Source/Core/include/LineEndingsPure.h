#ifndef SMATCHET_LINE_ENDINGS_PURE_H
#define SMATCHET_LINE_ENDINGS_PURE_H

#include <cstddef>
#include <string>

namespace smatchet {

/// `text` with every line ending ("\r\n", or a lone "\r") as a lone "\n".
inline std::string NormalizeLineEndings(std::string text) {
    if (text.find('\r') == std::string::npos) {
        return text;
    }
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\r') {
            out.push_back(text[i]);
        } else if (i + 1 == text.size() || text[i + 1] != '\n') {
            out.push_back('\n'); // a lone "\r" ends a line too
        }
    }
    return out;
}

} // namespace smatchet

#endif // SMATCHET_LINE_ENDINGS_PURE_H
