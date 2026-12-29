// DraftStore: the drafts file is shared by every running window and may be held by another program for a moment.
// Neither may cost the user a draft (#3015, #3016).

#include <doctest/doctest.h>

#include "DraftStore.h"
#include "Persistence/LocalCacheQueueLedger.h"

#include <ghc/filesystem.hpp>

#include <chrono>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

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
    /// Puts a drafts file where the folder is, while no save can be looking.
    void Replace(const DraftMap& map) const {
        std::unique_ptr<smatchet::persistence::FileLease> lease;
        while (smatchet::persistence::FileLease::TryAcquire(Path + ".lock", lease) !=
               smatchet::persistence::FileLease::Result::Held) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        fs::remove(Path);
        Write(map);
    }
    std::vector<std::string> Aside() const {
        std::vector<std::string> names;
        for (fs::directory_iterator it(Dir); it != fs::directory_iterator(); ++it) {
            if (it->path().filename().string().find(".unreadable-") != std::string::npos) {
                names.push_back(it->path().string());
            }
        }
        return names;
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

TEST_CASE("DraftStore: a save keeps what another window wrote meanwhile (#3015)") {
    StoreFile file;
    DraftMap before;
    before.Put("comments", "OLD-1", "posted by the other window", "", 100);
    before.Put("comments", "OLD-2", "posted by this window", "", 100);
    before.Put("comments", "OLD-3", "nobody touches this", "", 100);
    file.Write(before);
    StartAndWait(file.Path);

    DraftMap other = before; // the other window started from the same file
    other.Erase("comments", "OLD-1");
    other.Put("comments", "NEW-1", "typed in the other window", "", 200);
    file.Write(other);

    Erase("comments", "OLD-2");
    REQUIRE(Put("comments", "NEW-2", "typed in this window"));
    Stop();

    const DraftMap saved = file.Read();
    CHECK(saved.Size() == 3);
    CHECK(saved.Contains("comments", "NEW-1"));
    CHECK(saved.Contains("comments", "NEW-2"));
    CHECK(saved.Contains("comments", "OLD-3"));
    DraftEntry entry;
    CHECK(Get("comments", "NEW-1", entry));       // and this window knows about it now
    CHECK_FALSE(Get("comments", "OLD-1", entry)); // so its next save does not bring the posted one back
}

TEST_CASE("DraftStore: the newer text wins when both windows changed one draft") {
    DraftMap base;
    base.Put("comments", "A", "start", "", 1);
    DraftMap mine = base;
    mine.Put("comments", "A", "mine", "", 5);
    DraftMap theirs = base;
    theirs.Put("comments", "A", "theirs", "", 9);
    DraftEntry entry;
    REQUIRE(DraftMap::Merge(base, mine, theirs).Get("comments", "A", entry));
    CHECK(entry.Text == "theirs");
    REQUIRE(DraftMap::Merge(base, theirs, mine).Get("comments", "A", entry));
    CHECK(entry.Text == "theirs");
    theirs.Erase("comments", "A"); // text wins over an erase, whichever side it is on
    CHECK(DraftMap::Merge(base, mine, theirs).Contains("comments", "A"));
    CHECK(DraftMap::Merge(base, theirs, mine).Contains("comments", "A"));
}

TEST_CASE("DraftStore: a merge over the bounds drops the oldest drafts") {
    DraftLimits limits;
    limits.MaxEntries = 2;
    DraftMap mine(limits);
    mine.Put("s", "a", "x", "", 1);
    mine.Put("s", "z", "x", "", 4);
    DraftMap theirs(limits);
    theirs.Put("s", "b", "x", "", 2);
    theirs.Put("s", "c", "x", "", 3);
    const DraftMap merged = DraftMap::Merge(DraftMap(limits), mine, theirs);
    CHECK(merged.Size() == 2);
    CHECK(merged.Contains("s", "z"));
    CHECK(merged.Contains("s", "c"));
}

TEST_CASE("DraftStore: a file that cannot be read at the start is not written over (#3016)") {
    StoreFile file;
    DraftMap before;
    before.Put("comments", "OLD-1", "kept from yesterday", "", 100);
    before.Put("comments", "OLD-2", "erased before the file could be read", "", 100);
    fs::create_directories(file.Path); // a folder in its place: it exists, and reading it fails
    StartAndWait(file.Path);
    REQUIRE(Put("comments", "NEW-1", "typed today"));
    Erase("comments", "OLD-2");
    file.Replace(before); // the other program lets go
    Stop();

    const DraftMap saved = file.Read();
    CHECK(saved.Size() == 2);
    CHECK(saved.Contains("comments", "OLD-1"));
    CHECK(saved.Contains("comments", "NEW-1"));
}

TEST_CASE("DraftStore: a box emptied before the file was read does not erase the saved draft") {
    StoreFile file;
    DraftMap before;
    before.Put("comments", "OLD-1", "kept from yesterday", "", 100);
    fs::create_directories(file.Path);
    StartAndWait(file.Path);
    REQUIRE(Put("comments", "OLD-1", "x"));
    REQUIRE(Put("comments", "OLD-1", ""));
    file.Replace(before);
    Stop();
    CHECK(file.Read().Contains("comments", "OLD-1"));
}

TEST_CASE("DraftStore: a file no version here can read is kept under another name") {
    StoreFile file;
    {
        std::ofstream out(file.Path.c_str(), std::ios::binary);
        out << "{\"version\":99,\"drafts\":[]}";
    }
    StartAndWait(file.Path);
    REQUIRE(Put("comments", "NEW-1", "typed today"));
    Stop();
    CHECK(file.Read().Size() == 1);
    CHECK(file.Aside().size() == 1);
}

TEST_CASE("DraftStore: a missing file does not count as an erase of every draft") {
    StoreFile file;
    DraftMap before;
    before.Put("comments", "OLD-1", "kept", "", 100);
    file.Write(before);
    StartAndWait(file.Path);
    fs::remove(file.Path);
    REQUIRE(Put("comments", "NEW-1", "typed today"));
    Stop();
    CHECK(file.Read().Size() == 2);
}

TEST_CASE("DraftStore: a program's draft waits until the drafts file was read") {
    StoreFile file;
    DraftMap before;
    before.Put("summary", "popup", "typed yesterday", "", 100);
    fs::create_directories(file.Path);
    StartAndWait(file.Path);
    // Nobody can say yet whether a draft is kept, so neither "stored" nor an empty list would be true.
    CHECK(PutIfNone("popup", {{"summary", "from a program"}}, {}) == PutIfNoneResult::NotReady);
    std::vector<DraftInfo> kept;
    CHECK_FALSE(List(kept));
    file.Replace(before);
    REQUIRE(Put("comments", "NEW-1", "typed today")); // the save that reads the file
    Stop();
    DraftEntry entry;
    REQUIRE(file.Read().Get("summary", "popup", entry));
    CHECK(entry.Text == "typed yesterday");
}

TEST_CASE("DraftStore: a program's draft can be kept once the drafts file is readable, with nothing typed") {
    StoreFile file;
    DraftMap before;
    before.Put("comments", "OLD-1", "typed yesterday", "", 100);
    fs::create_directories(file.Path);
    StartAndWait(file.Path);
    std::vector<DraftInfo> kept;
    REQUIRE_FALSE(List(kept));
    file.Replace(before);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!List(kept) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(kept.size() == 1);
    CHECK(PutIfNone("popup", {{"summary", "from a program"}}, {}) == PutIfNoneResult::Stored);
    Stop();
    CHECK(file.Read().Size() == 2);
}

TEST_CASE("DraftStore: fields emptied before the file was read do not erase the saved drafts") {
    StoreFile file;
    DraftMap before;
    before.Put("summary", "popup", "kept from yesterday", "", 100);
    before.Put("description", "popup", "kept from yesterday", "", 100);
    fs::create_directories(file.Path);
    StartAndWait(file.Path);
    DraftEntry entry;
    REQUIRE(Put("summary", "popup", "x"));
    REQUIRE(Put("note", "popup", "about x"));
    EraseShown("popup", {"summary"}, {"summary", "description"}, {"note"});
    CHECK_FALSE(Get("note", "popup", entry)); // no text of this process is left for it
    CHECK_FALSE(Get("summary", "popup", entry));
    file.Replace(before);
    Stop();
    const DraftMap saved = file.Read();
    CHECK(saved.Contains("summary", "popup"));
    CHECK(saved.Contains("description", "popup"));
}

TEST_CASE("DraftStore: erasing what was shown keeps an unseen text and its note") {
    StoreFile file;
    REQUIRE(Put("summary", "popup", "x"));
    REQUIRE(Put("description", "popup", "never shown"));
    REQUIRE(Put("note", "popup", "about it"));
    EraseShown("popup", {"summary"}, {"summary", "description"}, {"note"});
    DraftEntry entry;
    CHECK_FALSE(Get("summary", "popup", entry));
    CHECK(Get("description", "popup", entry));
    CHECK(Get("note", "popup", entry));
    EraseShown("popup", {"description"}, {"summary", "description"}, {"note"});
    CHECK_FALSE(Get("note", "popup", entry));
}

TEST_CASE("DraftStore: an erase of several drafts holds when the file was not read yet") {
    StoreFile file;
    DraftMap before;
    before.Put("summary", "popup", "sent", "", 100);
    before.Put("description", "popup", "sent", "", 100);
    before.Put("comments", "OLD-1", "kept", "", 100);
    fs::create_directories(file.Path);
    StartAndWait(file.Path);
    EraseAll("popup", {"summary", "description"});
    file.Replace(before);
    Stop();
    const DraftMap saved = file.Read();
    CHECK(saved.Size() == 1);
    CHECK(saved.Contains("comments", "OLD-1"));
}
