#ifndef SMATCHET_TESTS_SOURCE_LITERAL_SCAN_H
#define SMATCHET_TESTS_SOURCE_LITERAL_SCAN_H

// Test-only scanner for the string literals of first-party C++ sources. Shared by the source-scanning guard tests
// (Core/PreferencesPathHints.test.cpp, Core/U8HexEscapeGuard.test.cpp) so each guard checks literal text without
// carrying its own tokenizer. Header-only, stdlib + ghc::filesystem.

#include <ghc/filesystem.hpp>

#include <cstddef>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace source_literal_scan {

namespace fs = ghc::filesystem;

// One string literal, or a run of adjacent literals joined into one.
struct Literal {
    std::string Text;        // escapes stay as written
    int Line = 0;            // line the first piece opens on
    bool U8 = false;         // some non-raw piece carries the u8 prefix
    bool HighEscape = false; // some non-raw piece holds a \x or octal escape whose value is 0x80 or above
};

inline bool IsHexDigit(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

inline bool IsIdentChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

inline int HexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : c - 'A' + 10;
}

// True when the \x escape whose 'x' sits at `pos` encodes 0x80 or above. A hex escape takes every hex digit that
// follows, so "\x0080" is 0x80; returning at 0x80 keeps the running value from overflowing.
inline bool HexEscapeIsHigh(const std::string& src, std::size_t pos) {
    unsigned value = 0;
    for (std::size_t j = pos + 1; j < src.size() && IsHexDigit(src[j]); ++j) {
        value = value * 16u + static_cast<unsigned>(HexValue(src[j]));
        if (value >= 0x80u) {
            return true;
        }
    }
    return false;
}

// True when the octal escape whose first digit sits at `pos` (one to three digits) encodes 0x80 or above.
inline bool OctalEscapeIsHigh(const std::string& src, std::size_t pos) {
    unsigned value = 0;
    for (std::size_t j = pos; j < src.size() && j < pos + 3 && src[j] >= '0' && src[j] <= '7'; ++j) {
        value = value * 8u + static_cast<unsigned>(src[j] - '0');
    }
    return value >= 0x80u;
}

// True when the escape whose character after the backslash sits at `pos` is a \x or octal escape of 0x80 or above.
inline bool NumericEscapeIsHigh(const std::string& src, std::size_t pos) {
    if (src[pos] == 'x') {
        return HexEscapeIsHigh(src, pos);
    }
    return src[pos] >= '0' && src[pos] <= '7' && OctalEscapeIsHigh(src, pos);
}

// True when the '"' at `quote` is preceded by a u8 prefix ("u8" not glued to a longer identifier).
inline bool HasU8Prefix(const std::string& src, std::size_t quote) {
    return quote >= 2 && src[quote - 1] == '8' && src[quote - 2] == 'u' && (quote == 2 || !IsIdentChar(src[quote - 3]));
}

// Reads the body of the ordinary (non-raw) literal whose opening quote is at `i`; leaves `i` past the closing quote.
inline std::string ReadQuotedBody(const std::string& src, std::size_t& i, int& line, bool& highEscape) {
    const std::size_t n = src.size();
    std::string body;
    ++i;
    while (i < n && src[i] != '"' && src[i] != '\n') {
        if (src[i] == '\\' && i + 1 < n) {
            if (src[i + 1] == '\n') {
                ++line; // line continuation: neither character is part of the text
            } else {
                highEscape = highEscape || NumericEscapeIsHigh(src, i + 1);
                body += src[i];
                body += src[i + 1];
            }
            i += 2;
            continue;
        }
        body += src[i];
        ++i;
    }
    if (i < n && src[i] == '"') {
        ++i;
    }
    return body;
}

// Skips a // or /* */ comment starting at `i`; returns false when `i` does not start one.
inline bool SkipComment(const std::string& src, std::size_t& i, int& line) {
    const std::size_t n = src.size();
    if (src[i] != '/' || i + 1 >= n) {
        return false;
    }
    if (src[i + 1] == '/') {
        while (i < n && src[i] != '\n') {
            ++i;
        }
        return true;
    }
    if (src[i + 1] == '*') {
        i += 2;
        while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) {
            line += src[i] == '\n' ? 1 : 0;
            ++i;
        }
        i += 2;
        return true;
    }
    return false;
}

// Skips the char literal (or digit separator, as in 1'000) at `i`. A char literal never spans a line.
inline void SkipCharLiteral(const std::string& src, std::size_t& i) {
    const std::size_t n = src.size();
    if (i > 0 && IsHexDigit(src[i - 1]) && i + 1 < n && IsHexDigit(src[i + 1])) {
        ++i; // digit separator
        return;
    }
    ++i;
    while (i < n && src[i] != '\'' && src[i] != '\n') {
        i += src[i] == '\\' ? 2 : 1;
    }
    if (i < n && src[i] == '\'') {
        ++i;
    }
}

// Reads the raw string whose 'R' is at `i` to its closing delimiter. Returns false (and leaves `i`) when unterminated.
inline bool ReadRawBody(const std::string& src, std::size_t& i, int& line, std::string& body) {
    const std::size_t open = src.find('(', i + 2);
    if (open == std::string::npos) {
        return false;
    }
    const std::string close = ")" + src.substr(i + 2, open - i - 2) + "\"";
    const std::size_t end = src.find(close, open + 1);
    if (end == std::string::npos) {
        return false;
    }
    body = src.substr(open + 1, end - open - 1);
    for (char ch : body) {
        line += ch == '\n' ? 1 : 0;
    }
    i = end + close.size();
    return true;
}

inline bool StartsRawString(const std::string& src, std::size_t i) {
    return src[i] == 'R' && i + 1 < src.size() && src[i + 1] == '"' &&
           (i == 0 || !IsIdentChar(src[i - 1]) || src[i - 1] == '8' || src[i - 1] == 'u' || src[i - 1] == 'U' ||
            src[i - 1] == 'L');
}

// The string literals of a C++ source, adjacent literals joined, comments and char literals skipped. Raw strings are
// read to their closing delimiter and never count as u8 / high-escape (they hold no escapes).
inline std::vector<Literal> ExtractLiterals(const std::string& src) {
    std::vector<Literal> out;
    int line = 1;
    bool joinable = false; // only whitespace (or an encoding prefix) since the last literal closed
    std::size_t i = 0;
    const std::size_t n = src.size();
    const auto append = [&out, &joinable](const std::string& body, int startLine, bool u8, bool highEscape) {
        if (joinable && !out.empty()) {
            out.back().Text += body;
            out.back().U8 = out.back().U8 || u8;
            out.back().HighEscape = out.back().HighEscape || highEscape;
        } else {
            out.push_back(Literal{body, startLine, u8, highEscape});
        }
        joinable = true;
    };
    while (i < n) {
        const char c = src[i];
        if (c == '\n' || c == ' ' || c == '\t' || c == '\r') {
            line += c == '\n' ? 1 : 0;
            ++i;
            continue;
        }
        if (SkipComment(src, i, line)) {
            continue;
        }
        if (c == '\'') {
            SkipCharLiteral(src, i);
            joinable = false;
            continue;
        }
        if (StartsRawString(src, i)) {
            const int startLine = line;
            std::string body;
            if (!ReadRawBody(src, i, line, body)) {
                break;
            }
            append(body, startLine, false, false);
            continue;
        }
        if (c == '"') {
            const int startLine = line;
            const bool u8 = HasU8Prefix(src, i);
            bool highEscape = false;
            const std::string body = ReadQuotedBody(src, i, line, highEscape);
            append(body, startLine, u8, highEscape);
            continue;
        }
        // A u8 / L / u / U prefix directly before a quote keeps the join open.
        if ((c == 'u' || c == 'U' || c == 'L' || c == '8') && i + 1 < n &&
            (src[i + 1] == '"' || src[i + 1] == '8' || src[i + 1] == 'R')) {
            ++i;
            continue;
        }
        joinable = false;
        ++i;
    }
    return out;
}

inline std::string ReadFile(const fs::path& path) {
    std::ifstream in(path.string(), std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Calls `visit` for every first-party C++ file (.cpp/.h/.hpp/.inl) under `root`, skipping ThirdParty/ trees.
inline void ForEachSourceFile(const fs::path& root, const std::function<void(const fs::path&)>& visit) {
    for (fs::recursive_directory_iterator it(root), end; it != end; ++it) {
        const fs::path& p = it->path();
        if (it->is_directory()) {
            if (p.filename() == "ThirdParty") {
                it.disable_recursion_pending();
            }
            continue;
        }
        const std::string ext = p.extension().string();
        if (ext == ".cpp" || ext == ".h" || ext == ".hpp" || ext == ".inl") {
            visit(p);
        }
    }
}

} // namespace source_literal_scan

#endif // SMATCHET_TESTS_SOURCE_LITERAL_SCAN_H
