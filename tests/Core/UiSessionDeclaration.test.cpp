// g_ui used to be re-declared in every file that read it. A copy compiles today and goes wrong silently the day
// the type or the linkage of the real declaration changes, so the header holds the only one.

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>

#include <cstddef>
#include <fstream>
#include <string>
#include <vector>

namespace fs = ghc::filesystem;

namespace {

// `line` declares g_ui without defining it; a comment that quotes the declaration does not count.
bool DeclaresUiSession(const std::string& line) {
    const std::size_t start = line.find_first_not_of(" \t");
    return start != std::string::npos && line.compare(start, 7, "extern ") == 0 &&
           line.find("UiDrawSession", start) != std::string::npos && line.find("g_ui;", start) != std::string::npos;
}

} // namespace

TEST_CASE("g_ui declaration: the scan sees a declaration and nothing else") {
    CHECK(DeclaresUiSession("extern UiDrawSession g_ui;"));
    CHECK(DeclaresUiSession("    extern struct UiDrawSession g_ui; // why"));
    CHECK_FALSE(DeclaresUiSession("// extern UiDrawSession g_ui;"));
    CHECK_FALSE(DeclaresUiSession("UiDrawSession g_ui;"));
    CHECK_FALSE(DeclaresUiSession(""));
}

TEST_CASE("g_ui declaration: SmatchetUiSession.h holds the only one in Source/ and tests/") {
    const fs::path root(SMATCHET_TESTS_REPO_ROOT);
    std::vector<std::string> found;
    for (const char* dir : {"Source", "tests"}) {
        for (const auto& entry : fs::recursive_directory_iterator(root / dir)) {
            const std::string ext = entry.path().extension().string();
            if (ext != ".cpp" && ext != ".h") {
                continue;
            }
            /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - unit test reading source files, no UI thread here
            std::ifstream in(entry.path().string());
            for (std::string line; std::getline(in, line);) {
                if (DeclaresUiSession(line)) {
                    found.push_back(fs::relative(entry.path(), root).generic_string());
                }
            }
        }
    }
    // One check per file, so a failure names each copy; the count then catches a missing or doubled declaration.
    for (const std::string& path : found) {
        CHECK(path == "Source/Core/include/Ui/SmatchetUiSession.h");
    }
    CHECK(found.size() == 1);
}
