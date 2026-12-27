#ifndef SMATCHET_PLAN_DOC_INDEX_H
#define SMATCHET_PLAN_DOC_INDEX_H

// Where the Plan Docs viewer looks for documents and how it reads one. No ImGui and no state, so
// tests/Core/PlanDocIndex.test.cpp runs it over a temp tree. Everything here does file I/O: worker thread only
// (Pillar 2). Paths are UTF-8 strings in generic form ('/' separators).

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <ios>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace smatchet {
namespace plan_docs {

struct IndexResult {
    ghc::filesystem::path repoRoot; ///< Empty when no checkout was found.
    std::vector<std::string> files; ///< Absolute; one folder after the other, each sorted.
};

/// The scanned folders, relative to the checkout, in picker order. The window's empty-state text names them.
inline std::array<const char*, 3> DocFolders() { return {{"docs/plans/active", "docs/plans/shipped", "docs/adr"}}; }

/// Walks up from `start` to the first folder that holds one of DocFolders(); empty when there is none within
/// `maxDepth` levels.
inline ghc::filesystem::path FindRepoRoot(const ghc::filesystem::path& start, std::size_t maxDepth = 8) {
    namespace fs = ghc::filesystem;
    std::error_code ec;
    fs::path dir = start;
    if (dir.is_relative()) {
        dir = fs::absolute(dir, ec);
        if (ec) {
            return fs::path();
        }
    }
    for (std::size_t depth = 0; depth <= maxDepth; ++depth) {
        for (const char* folder : DocFolders()) {
            std::error_code statEc;
            if (fs::is_directory(dir / folder, statEc) && !statEc) {
                return dir;
            }
        }
        const fs::path parent = dir.parent_path();
        if (parent.empty() || parent == dir) {
            break;
        }
        dir = parent;
    }
    return fs::path();
}

/// The `*.md` files directly in `dir` (no recursion), sorted. Empty when it is missing or cannot be listed.
inline std::vector<std::string> ListMarkdownFiles(const ghc::filesystem::path& dir) {
    namespace fs = ghc::filesystem;
    std::vector<std::string> out;
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    if (ec) {
        return out;
    }
    const fs::directory_iterator end;
    while (it != end) {
        const fs::path& p = it->path();
        const std::string ext = p.extension().generic_string();
        std::error_code fileEc;
        if ((ext == ".md" || ext == ".MD") && it->is_regular_file(fileEc) && !fileEc) {
            out.push_back(p.generic_string());
        }
        it.increment(ec);
        if (ec) {
            break;
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

/// Every document of the checkout that contains `start`.
inline IndexResult BuildIndex(const ghc::filesystem::path& start) {
    IndexResult out;
    out.repoRoot = FindRepoRoot(start);
    if (out.repoRoot.empty()) {
        return out;
    }
    for (const char* folder : DocFolders()) {
        std::vector<std::string> files = ListMarkdownFiles(out.repoRoot / folder);
        out.files.insert(out.files.end(), std::make_move_iterator(files.begin()), std::make_move_iterator(files.end()));
    }
    return out;
}

/// The first `cap` bytes of the file at `pathUtf8`; `oversize` says whether there was more. Empty when it cannot
/// be read, and then `readable` is false, which an empty result alone does not say. Opened through a path, not the
/// narrow string: on Windows that string would be read in the ANSI code page, and a name outside it could not be opened
/// (#3262).
inline std::string ReadCapped(const std::string& pathUtf8, std::size_t cap, bool& oversize, bool& readable) {
    oversize = false;
    readable = false;
    /* PILLAR2_WORKER_ONLY */ // est-latency: ~5ms — <=1 MiB read on the std::async worker owned by
                              // ViewerState::loadFuture; no frame budget applies.
    ghc::filesystem::ifstream in(ghc::filesystem::path(pathUtf8), std::ios::binary);
    if (!in.is_open()) {
        return std::string();
    }
    std::string out;
    out.resize(cap + 1);
    in.read(&out[0], static_cast<std::streamsize>(out.size()));
    const std::streamsize got = in.gcount();
    readable = !in.bad();
    out.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
    if (out.size() > cap) {
        out.resize(cap);
        oversize = true;
    }
    return out;
}

} // namespace plan_docs
} // namespace smatchet

#endif // SMATCHET_PLAN_DOC_INDEX_H
