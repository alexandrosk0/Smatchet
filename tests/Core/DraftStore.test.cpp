// DraftStore as it behaves today, before the fixes for #3015 and #3016: both cases pin a loss of the user's text, and
// the fixes change these expectations.

#include <doctest/doctest.h>

#include "DraftStore.h"

#include <ghc/filesystem.hpp>

#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

using namespace smatchet::drafts;

namespace {

namespace fs = ghc::filesystem;

struct StoreFile {
    fs::path Dir;
    std::string Path;
    StoreFile() {
        Dir = fs::temp_directory_path() /
              ("smatchet_drafts_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(Dir);
        Path = (Dir / "drafts.json").string();
        Stop();
        ResetForTests();
    }
    ~StoreFile() {
        Stop();
        ResetForTests();
        std::error_code ec;
        fs::remove_all(Dir, ec);
    }
    StoreFile(const StoreFile&) = delete;
    StoreFile& operator=(const StoreFile&) = delete;

    DraftMap Read() const {
        std::ifstream in(Path.c_str(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        DraftMap map;
        std::string err;
        REQUIRE_MESSAGE(DraftMap::FromJson(text, DraftLimits(), map, err), err);
        return map;
    }
    void Write(const DraftMap& map) const {
        std::ofstream out(Path.c_str(), std::ios::binary | std::ios::trunc);
        out << map.ToJson();
    }
};

void StartAndWait(const std::string& path) {
    Start(path);
    for (int i = 0; i < 1000 && !IsLoaded(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(IsLoaded());
}

} // namespace

TEST_CASE("DraftStore: a save replaces what another window wrote meanwhile (today, #3015)") {
    StoreFile file;
    DraftMap before;
    before.Put("comments", "OLD-1", "posted by the other window", "", 100);
    file.Write(before);
    StartAndWait(file.Path);

    DraftMap other = before; // the other window started from the same file
    other.Erase("comments", "OLD-1");
    other.Put("comments", "NEW-1", "typed in the other window", "", 200);
    file.Write(other);
    REQUIRE(Put("comments", "NEW-2", "typed in this window"));
    Stop();

    const DraftMap saved = file.Read();
    CHECK(saved.Size() == 2);
    CHECK(saved.Contains("comments", "OLD-1"));
    CHECK(saved.Contains("comments", "NEW-2"));
    CHECK_FALSE(saved.Contains("comments", "NEW-1"));
}

TEST_CASE("DraftStore: a file that cannot be read at the start is written over (today, #3016)") {
    StoreFile file;
    DraftMap before;
    before.Put("comments", "OLD-1", "kept from yesterday", "", 100);
    fs::create_directories(file.Path); // a folder in its place: it exists, and reading it fails
    StartAndWait(file.Path);
    fs::remove(file.Path);
    file.Write(before); // the other program lets go
    REQUIRE(Put("comments", "NEW-1", "typed today"));
    Stop();

    const DraftMap saved = file.Read();
    CHECK(saved.Size() == 1);
    CHECK(saved.Contains("comments", "NEW-1"));
}
