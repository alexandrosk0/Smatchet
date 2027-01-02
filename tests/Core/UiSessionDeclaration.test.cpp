// g_ui used to be re-declared in every file that read it. A copy compiles today and goes wrong silently the day
// the type or the linkage of the real declaration changes, so the header holds the only one.

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>

#include <cstddef>
#include <fstream>
#include <regex>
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

// A fixed text buffer cuts a longer value without a word, and a save then stores the cut one: a stored API token of
// 512 bytes or more was lost that way. New text fields edit a std::string (Ui/SmatchetInput.h).
TEST_CASE("fixed text buffers: the UI gets no new one, and none holds a credential") {
    constexpr std::size_t kMostAllowed = 21; // lower it when you remove one; never raise it
    const std::regex fixedBuffer(R"(\bchar\s+(\w*Buf)\s*\[)");
    const std::regex credential("token|key|pat(?!h)|secret|password", std::regex::icase);
    const fs::path root(SMATCHET_TESTS_REPO_ROOT);
    std::vector<std::string> found;
    for (const char* dir : {"Source/Core/include/Ui", "Source/Core/src/Ui", "Source/Plugins/Whisper"}) {
        for (const auto& entry : fs::recursive_directory_iterator(root / dir)) {
            const std::string ext = entry.path().extension().string();
            if (ext != ".cpp" && ext != ".h") {
                continue;
            }
            /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - unit test reading source files, no UI thread here
            std::ifstream in(entry.path().string());
            for (std::string line; std::getline(in, line);) {
                std::smatch match;
                if (std::regex_search(line, match, fixedBuffer)) {
                    const std::string name = match[1].str();
                    found.push_back(fs::relative(entry.path(), root).generic_string() + ": " + name);
                    CAPTURE(found.back());
                    CHECK_FALSE(std::regex_search(name, credential));
                }
            }
        }
    }
    CHECK(found.size() > 0); // the scan still sees them
    CHECK(found.size() <= kMostAllowed);
}

// A plain assignment to a stored token gives its old memory back with the old token in it, when the new one needs a
// larger block. Use SecureAssign, or TrimSecret (SmatchetPreferencesUi_detail.h).
TEST_CASE("stored secrets: the UI replaces none by a plain assignment") {
    const std::regex assigned(R"((?:\.|->)\w*(?:Token|ApiKey|Pat)(?:Buf)?\s*=(?!=))");
    CHECK(std::regex_search("    cfg.ApiToken = d.tokenBuf;", assigned)); // what the scan must see
    CHECK(std::regex_search("dst->AiDeepSeekApiKey=key;", assigned));
    CHECK_FALSE(std::regex_search("if (cfg.ApiToken == saved) {", assigned));
    CHECK_FALSE(std::regex_search("smatchet::SecureAssign(cfg.GitHubPat, d.githubPatBuf);", assigned));
    const fs::path root(SMATCHET_TESTS_REPO_ROOT);
    std::size_t files = 0;
    for (const char* dir : {"Source/Core/include/Ui", "Source/Core/src/Ui", "Source/Plugins/Whisper"}) {
        for (const auto& entry : fs::recursive_directory_iterator(root / dir)) {
            const std::string ext = entry.path().extension().string();
            if (ext != ".cpp" && ext != ".h") {
                continue;
            }
            ++files;
            /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - unit test reading source files, no UI thread here
            std::ifstream in(entry.path().string());
            int number = 0;
            for (std::string line; std::getline(in, line);) {
                ++number;
                INFO(fs::relative(entry.path(), root).generic_string() << ":" << number);
                CHECK_FALSE(std::regex_search(line, assigned));
            }
        }
    }
    CHECK(files > 0);
}
