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
using smatchet::persistence::FileLease;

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
    /// What another running window holds: the first one's number is 1.
    std::unique_ptr<FileLease> OtherWindow(int number) const {
        std::unique_ptr<FileLease> lease;
        REQUIRE(FileLease::TryAcquire(Path + ".window" + std::to_string(number) + ".lock", lease) ==
                FileLease::Result::Held);
        return lease;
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

namespace {

const char* const kSummary = "quickcreate.summary";
const char* const kDescription = "quickcreate.description";

std::string TextOf(const DraftMap& map, const std::string& surface, const std::string& scope) {
    DraftEntry entry;
    return map.Get(surface, scope, entry) ? entry.Text : std::string();
}

/// What the Create issue window does while it is open and empty.
bool WaitAndTake(std::chrono::seconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
        if (TakeLeftBehindNewIssue()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

/// Long enough for a check of the worker: the first comes at once.
bool WaitAndTakeShort() { return WaitAndTake(std::chrono::seconds(1)); }

std::string KeptHere(const std::string& surface) {
    DraftEntry entry;
    return Get(surface, "popup", entry) ? entry.Text : std::string();
}

} // namespace

TEST_CASE("DraftStore: two windows' unsent new issues are neither shown, mixed nor removed in the other (#3514)") {
    StoreFile file;
    const std::unique_ptr<FileLease> other = file.OtherWindow(1);
    DraftMap theirs;
    theirs.Put(kSummary, "popup", "typed in the first window", "", 100);
    file.Write(theirs);
    StartAndWait(file.Path);

    CHECK(KeptHere(kSummary).empty());
    CHECK_FALSE(WaitAndTakeShort()); // its window still runs
    REQUIRE(Put(kDescription, "popup", "typed in the second window"));
    Stop();
    DraftMap saved = file.Read();
    CHECK(saved.Size() == 2);
    CHECK(TextOf(saved, kSummary, "popup") == "typed in the first window");
    CHECK(TextOf(saved, kDescription, "popup.2") == "typed in the second window");

    ResetForTests();         // or the texts would come from memory
    StartAndWait(file.Path); // the second window again: its own draft is back, and Clear takes only that
    CHECK(KeptHere(kDescription) == "typed in the second window");
    CHECK(KeptHere(kSummary).empty());
    EraseAll("popup", {kSummary, kDescription});
    Stop();
    saved = file.Read();
    CHECK(saved.Size() == 1);
    CHECK(TextOf(saved, kSummary, "popup") == "typed in the first window");
}

TEST_CASE("DraftStore: the new issue of a window that has ended comes up in the next one") {
    StoreFile file;
    DraftMap before;
    before.Put(kSummary, "popup.2", "left behind", "", 100);
    before.Put(kDescription, "popup.2", "its text", "", 100);
    before.Put("quickcreate.maybe_created", "popup", "1", "", 50); // a note whose text is gone
    file.Write(before);
    StartAndWait(file.Path);

    CHECK(KeptHere(kSummary).empty()); // nobody asked for it yet
    REQUIRE(WaitAndTake(std::chrono::seconds(10)));
    CHECK(KeptHere(kSummary) == "left behind");
    CHECK(KeptHere(kDescription) == "its text");
    CHECK(KeptHere("quickcreate.maybe_created").empty());
    CHECK_FALSE(TakeLeftBehindNewIssue());
    Stop();

    const DraftMap saved = file.Read();
    CHECK(saved.Size() == 2);
    CHECK(TextOf(saved, kSummary, "popup") == "left behind");
    CHECK(TextOf(saved, kDescription, "popup") == "its text");
}

TEST_CASE("DraftStore: a new issue whose window ended while it was being created still says so in the next one") {
    StoreFile file;
    DraftMap before;
    before.Put(kSummary, "popup.2", "left behind", "", 100);
    before.Put("quickcreate.maybe_created", "popup.2", "1", "", 100); // set as the create starts (#3255)
    before.Put("quickcreate.mention_site", "popup.2", "their-site", "", 100);
    file.Write(before);
    StartAndWait(file.Path);
    REQUIRE(WaitAndTake(std::chrono::seconds(10)));
    CHECK(KeptHere(kSummary) == "left behind");
    CHECK(KeptHere("quickcreate.maybe_created") == "1"); // or the user would create it again, unwarned
    CHECK(KeptHere("quickcreate.mention_site") == "their-site");
    Stop();

    const DraftMap saved = file.Read();
    CHECK(saved.Size() == 3);
    CHECK(TextOf(saved, "quickcreate.maybe_created", "popup") == "1");
}

TEST_CASE("DraftStore: a window's own new issue is not replaced by one that was left behind") {
    StoreFile file;
    DraftMap before;
    before.Put(kSummary, "popup", "mine", "", 100);
    before.Put(kSummary, "popup.2", "left behind", "", 200);
    file.Write(before);
    StartAndWait(file.Path);
    CHECK_FALSE(WaitAndTakeShort());
    CHECK(KeptHere(kSummary) == "mine");
    Erase(kSummary, "popup");
    CHECK(WaitAndTake(std::chrono::seconds(10))); // once it is sent or cleared, the other is still there
    CHECK(KeptHere(kSummary) == "left behind");
}

TEST_CASE("DraftStore: a new issue comes up once its window ends, with what it saved last") {
    StoreFile file;
    std::unique_ptr<FileLease> other = file.OtherWindow(1);
    StartAndWait(file.Path); // the other window has kept nothing so far, and this one saves nothing that would tell it
    CHECK_FALSE(WaitAndTakeShort());

    DraftMap theirs;
    theirs.Put(kSummary, "popup", "typed later", "", 200);
    file.Write(theirs);
    other.reset();
    REQUIRE(WaitAndTake(std::chrono::seconds(10)));
    CHECK(KeptHere(kSummary) == "typed later");
    Stop();
    CHECK(file.Read().Size() == 1);
}

TEST_CASE("DraftStore: an ended window's number is free again once nobody waits for its new issue") {
    StoreFile file;
    std::unique_ptr<FileLease> other = file.OtherWindow(1);
    DraftMap theirs;
    theirs.Put(kSummary, "popup", "typed in the first window", "", 100);
    file.Write(theirs);
    StartAndWait(file.Path);
    other.reset();
    TakeLeftBehindNewIssue(); // Create issue opened, and closed again
    const auto takes = [&file, &other] {
        return FileLease::TryAcquire(file.Path + ".window1.lock", other) == FileLease::Result::Held;
    };
    // Each look takes the number itself for a moment. The store looks at once, and only once more two seconds later
    // when it finds it taken: let it go first, then look rarely, until that second time is over too.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    bool heldForTheOffer = false;
    for (int i = 0; i < 60 && !heldForTheOffer; ++i) {
        heldForTheOffer = !takes();
        other.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(heldForTheOffer);
    bool free = false;
    for (int i = 0; i < 2000 && !free; ++i) { // the first window starts again: it has to get its number, and its draft
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        free = takes();
    }
    CHECK(free);
    CHECK(KeptHere(kSummary).empty());
    Stop();
    CHECK(TextOf(file.Read(), kSummary, "popup") == "typed in the first window");
}

TEST_CASE("DraftStore: an issue its window sent before it ended does not hide the next one left behind") {
    StoreFile file;
    std::unique_ptr<FileLease> other = file.OtherWindow(1);
    DraftMap theirs;
    theirs.Put(kSummary, "popup", "sent later", "", 100);
    file.Write(theirs);
    StartAndWait(file.Path);
    file.Replace(DraftMap()); // sent, and the window closes
    other.reset();
    CHECK_FALSE(WaitAndTakeShort());
    DraftMap third;
    third.Put(kSummary, "popup.3", "left behind", "", 200);
    file.Replace(third);
    REQUIRE(WaitAndTake(std::chrono::seconds(10)));
    CHECK(KeptHere(kSummary) == "left behind");
}

TEST_CASE("DraftStore: a new issue is not offered while its last text cannot be read") {
    StoreFile file;
    std::unique_ptr<FileLease> other = file.OtherWindow(1);
    DraftMap theirs;
    theirs.Put(kSummary, "popup", "early", "", 100);
    file.Write(theirs);
    StartAndWait(file.Path);
    theirs.Put(kSummary, "popup", "early and late", "", 200);
    file.Replace(theirs);
    std::unique_ptr<FileLease> saving; // a third window saves, longer than this one waits for it
    REQUIRE(FileLease::TryAcquire(file.Path + ".lock", saving) == FileLease::Result::Held);
    other.reset();
    CHECK_FALSE(WaitAndTake(std::chrono::seconds(3)));
    saving.reset();
    REQUIRE(WaitAndTake(std::chrono::seconds(10)));
    CHECK(KeptHere(kSummary) == "early and late");
    Stop();
    CHECK(file.Read().Size() == 1);
}

TEST_CASE("DraftStore: an ended window's number stays taken until its new issue was saved as this window's own") {
    StoreFile file;
    std::unique_ptr<FileLease> other = file.OtherWindow(1);
    DraftMap theirs;
    theirs.Put(kSummary, "popup", "left behind", "", 100);
    file.Write(theirs);
    StartAndWait(file.Path);
    other.reset();
    REQUIRE(WaitAndTake(std::chrono::seconds(10)));
    std::unique_ptr<FileLease> saving; // so the save that follows cannot succeed yet
    REQUIRE(FileLease::TryAcquire(file.Path + ".lock", saving) == FileLease::Result::Held);
    const auto free = [&file, &other] {
        const bool got = FileLease::TryAcquire(file.Path + ".window1.lock", other) == FileLease::Result::Held;
        other.reset();
        return got;
    };
    bool freeTooSoon = false; // a window that starts now would load the same draft as its own
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (!freeTooSoon && std::chrono::steady_clock::now() < until) {
        freeTooSoon = free();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK_FALSE(freeTooSoon);
    CHECK(TextOf(file.Read(), kSummary, "popup") == "left behind");

    saving.reset();
    bool freed = false;
    for (int i = 0; i < 4000 && !freed; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        freed = free();
    }
    CHECK(freed);
    CHECK(TextOf(file.Read(), kSummary, "popup.2") == "left behind");
    CHECK(TextOf(file.Read(), kSummary, "popup").empty());
    Stop();
}

TEST_CASE("DraftStore: without window locks the unsent new issue is kept as before") {
    StoreFile file;
    fs::create_directories(file.Path + ".window1.lock"); // cannot be opened as a file
    DraftMap before;
    before.Put(kSummary, "popup", "mine", "", 100);
    before.Put(kSummary, "popup.2", "perhaps another window's", "", 100);
    file.Write(before);
    StartAndWait(file.Path);
    CHECK(KeptHere(kSummary) == "mine");
    Erase(kSummary, "popup");
    CHECK_FALSE(WaitAndTakeShort()); // nothing says whether its window has ended
    Stop();
    CHECK(TextOf(file.Read(), kSummary, "popup.2") == "perhaps another window's");
}
