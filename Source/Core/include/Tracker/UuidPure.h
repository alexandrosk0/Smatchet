#pragma once

#include <cstddef>
#include <string>

/// True for 8-4-4-4-12 hex digits with hyphens, in either case.
inline bool IsUuid(const std::string& text) {
    if (text.size() != 36) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        const bool wantsDash = i == 8 || i == 13 || i == 18 || i == 23;
        if (wantsDash ? c != '-' : !hex) {
            return false;
        }
    }
    return true;
}
