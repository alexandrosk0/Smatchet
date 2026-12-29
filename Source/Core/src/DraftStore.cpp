// DraftStore.cpp — the process-wide draft store and its file worker. See DraftStore.h for the contract
// and docs/plans/input-ux-w2-drafts-undo.md for the design.
//
// Threading: `State().mu` guards the map and the flags. The UI thread holds it only for a map update or
// a lookup. The worker holds it to copy the map and clear the dirty flag, then reads, merges and writes
// with the lock released, so a slow disk never reaches the frame (Pillar 2; Persistence/AGENTS.md —
// all persistence I/O off the UI thread).

#include "DraftStore.h"

#include "Config/ConfigManager.h" // GetUserDataDirectory, AtomicWriteTextFile (temp + fsync + rename, 0600)
#include "Logger.h"
#include "Persistence/LocalCacheQueueLedger.h" // FileLease

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace smatchet {
namespace drafts {
namespace {

namespace fs = ghc::filesystem;
using Clock = std::chrono::steady_clock;

// After a failed write, wait this long before trying again so a full disk is not retried every pause.
constexpr std::chrono::seconds kRetryAfterFailedWrite(5);
/// While the file was there at the start and could not be read: how often the worker looks again.
constexpr std::chrono::seconds kRetryFirstRead(1);
// How long the start, and the last save, wait for a file another program (a virus scanner, a backup, a second window)
// holds just now.
constexpr std::chrono::milliseconds kBusyFileWait(1500);
constexpr std::chrono::milliseconds kBusyFilePoll(50);
constexpr std::size_t kMaxEarlyErases = 1000;

/// An erase asked for before the drafts file could be read: the draft may be in the file.
struct EarlyErase {
    std::string Surface;
    std::string Scope;
    std::string Text;
    bool WholeSurface = false;
    bool OnlyIfText = false;
};

struct StoreState {
    std::mutex mu;
    std::condition_variable cv;
    DraftMap map;
    /// What the file held when it was last read or written: tells an erase in the other window from a draft that was
    /// only typed here. Worker only, once `fileKnown`.
    DraftMap onDisk;
    bool fileKnown = true; ///< false from Start until the file was read once
    std::vector<EarlyErase> earlyErases;
    std::thread worker;
    bool running = false;
    bool stopRequested = false;
    bool loaded = true; // a store that was never started has nothing to load
    bool dirty = false;
    Clock::time_point lastChange{};
    Clock::time_point firstUnsavedChange{};
    Clock::time_point notBefore{};

    ~StoreState() {
        // Static destruction: Stop() was not called (a test binary, an abnormal exit). Join without the
        // final write; the logger and ConfigManager may already be gone.
        std::thread pending;
        {
            std::lock_guard<std::mutex> lk(mu);
            stopRequested = true;
            dirty = false;
            pending = std::move(worker);
        }
        cv.notify_all();
        if (pending.joinable()) {
            pending.join();
        }
    }
};

StoreState& State() {
    static StoreState s;
    return s;
}

std::int64_t NowUnixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Caller holds the lock.
void MarkChangedLocked(StoreState& s) {
    const Clock::time_point now = Clock::now();
    if (!s.dirty) {
        s.firstUnsavedChange = now;
    }
    s.dirty = true;
    s.lastChange = now;
}

// Caller holds the lock. True when the erase has to wait for the file, so there is something to save.
bool RememberEraseLocked(StoreState& s, EarlyErase erase) {
    if (s.fileKnown || s.earlyErases.size() >= kMaxEarlyErases) {
        return false;
    }
    s.earlyErases.push_back(std::move(erase));
    return true;
}

enum class FileRead {
    Read,
    Missing,    ///< there is no file, or an empty one
    Unreadable, ///< it is there and cannot be read now
    Unusable    ///< it is not a drafts file this build reads
};

FileRead ReadDraftFile(const std::string& path, DraftMap& out) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 5ms - one small file read, on the draft store worker
    out.Clear();
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    const fs::file_status status = fs::status(p, ec);
    if (status.type() == fs::file_type::not_found) {
        return FileRead::Missing;
    }
    const std::uintmax_t size = ec ? 0 : fs::file_size(p, ec);
    if (ec || status.type() == fs::file_type::directory) {
        return FileRead::Unreadable;
    }
    if (size == 0) {
        return FileRead::Missing;
    }
    if (size > kMaxDraftFileBytes) {
        LOG_WARN("DraftStore: '%s' is %llu bytes, over the %llu byte cap", path.c_str(),
                 static_cast<unsigned long long>(size), static_cast<unsigned long long>(kMaxDraftFileBytes));
        return FileRead::Unusable;
    }
    fs::ifstream in(p, std::ios::binary);
    if (!in.is_open()) {
        return FileRead::Unreadable;
    }
    std::string text(static_cast<std::size_t>(size), '\0');
    in.read(&text[0], static_cast<std::streamsize>(size));
    if (static_cast<std::uintmax_t>(in.gcount()) != size) {
        return FileRead::Unreadable;
    }
    std::string err;
    if (!DraftMap::FromJson(text, out.Limits(), out, err)) {
        LOG_WARN("DraftStore: '%s' is not a usable drafts file (%s)", path.c_str(), err.c_str());
        out.Clear();
        return FileRead::Unusable;
    }
    return FileRead::Read;
}

bool StopRequested(StoreState& s) {
    std::lock_guard<std::mutex> lk(s.mu);
    return s.stopRequested;
}

// Reads the file, waiting a moment for one that is held by another program.
FileRead ReadDraftFileWaiting(StoreState& s, const std::string& path, bool evenWhenStopping, DraftMap& out) {
    const Clock::time_point deadline = Clock::now() + kBusyFileWait;
    for (;;) {
        const FileRead read = ReadDraftFile(path, out);
        if (read != FileRead::Unreadable || Clock::now() >= deadline || (!evenWhenStopping && StopRequested(s))) {
            return read;
        }
        std::this_thread::sleep_for(kBusyFilePoll);
    }
}

// Caller holds the lock. The file was read for the first time: takes over its drafts, except those erased or typed
// again before that.
void ApplyFirstReadLocked(StoreState& s, const DraftMap& disk) {
    DraftMap kept = disk;
    for (const EarlyErase& erase : s.earlyErases) {
        if (erase.WholeSurface) {
            kept.EraseSurface(erase.Surface);
        } else if (erase.OnlyIfText) {
            kept.EraseIfText(erase.Surface, erase.Scope, erase.Text);
        } else {
            kept.Erase(erase.Surface, erase.Scope);
        }
    }
    s.earlyErases.clear();
    s.map.MergeUnder(kept);
    s.onDisk = disk;
    s.fileKnown = true;
}

// Keeps a file nobody here can use, under another name, so the next save does not destroy it.
bool MoveDraftFileAside(const std::string& path) {
    const std::string aside = path + ".unreadable-" + std::to_string(static_cast<long long>(NowUnixMs()));
    std::error_code ec;
    fs::rename(fs::u8path(path), fs::u8path(aside), ec);
    if (ec) {
        LOG_WARN("DraftStore: could not move '%s' aside: %s", path.c_str(), ec.message().c_str());
        return false;
    }
    LOG_WARN("DraftStore: kept the drafts file that could not be read as '%s'", aside.c_str());
    return true;
}

void LoadOnWorker(StoreState& s, const std::string& path) {
    DraftMap disk(s.map.Limits());
    const FileRead read = ReadDraftFileWaiting(s, path, false, disk);
    if (read == FileRead::Unreadable) {
        LOG_WARN("DraftStore: '%s' cannot be read now; the worker keeps trying", path.c_str());
    }
    std::lock_guard<std::mutex> lk(s.mu);
    if (read != FileRead::Unreadable) {
        ApplyFirstReadLocked(s, disk);
    }
    s.loaded = true;
}

// Tries once more to read the file that could not be read at the start. Called with the lock released.
void RetryFirstReadOnWorker(StoreState& s, const std::string& path) {
    std::unique_ptr<persistence::FileLease> lease; // without it, another instance could be replacing the file now
    if (persistence::FileLease::TryAcquire(path + ".lock", lease) == persistence::FileLease::Result::InUse) {
        return;
    }
    DraftMap disk(s.map.Limits());
    if (ReadDraftFile(path, disk) == FileRead::Unreadable) {
        return;
    }
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.fileKnown) {
        ApplyFirstReadLocked(s, disk);
        LOG_INFO("DraftStore: '%s' can be read now", path.c_str());
    }
}

// Serializes this window's saves with those of any other window on the same file. Null when the folder has no locks.
bool LockDraftFile(const std::string& path, std::unique_ptr<persistence::FileLease>& lease) {
    const Clock::time_point deadline = Clock::now() + kBusyFileWait;
    for (;;) {
        const persistence::FileLease::Result result = persistence::FileLease::TryAcquire(path + ".lock", lease);
        if (result != persistence::FileLease::Result::InUse) {
            return true;
        }
        if (Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(kBusyFilePoll);
    }
}

// Merges `snapshot` with what the file holds now and writes the result. Called with the lock released.
bool SaveOnWorker(StoreState& s, const std::string& path, DraftMap snapshot, bool finalWrite) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 10ms - read, merge and atomically replace one small file, on the worker
    std::unique_ptr<persistence::FileLease> lease;
    if (!LockDraftFile(path, lease)) {
        LOG_WARN("DraftStore: another window is still saving '%s'", path.c_str());
        if (!finalWrite) {
            return false;
        }
    }
    DraftMap disk(snapshot.Limits());
    const FileRead read = ReadDraftFileWaiting(s, path, finalWrite, disk);
    if (read == FileRead::Unreadable && !finalWrite) {
        LOG_WARN("DraftStore: '%s' cannot be read now, so it is not written over", path.c_str());
        return false;
    }
    if ((read == FileRead::Unreadable || read == FileRead::Unusable) && !MoveDraftFileAside(path)) {
        return false;
    }
    DraftMap merged(snapshot.Limits());
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.fileKnown) {
            ApplyFirstReadLocked(s, disk);
            snapshot = s.map;
        }
        // Without a file nothing says what the other window did: nothing changed there.
        merged = DraftMap::Merge(s.onDisk, snapshot, read == FileRead::Read ? disk : s.onDisk);
    }
    const bool alreadyThere = read == FileRead::Read && merged.SameDrafts(disk);
    if (!alreadyThere && !ConfigManager::AtomicWriteTextFile(path, merged.ToJson())) {
        return false;
    }
    std::lock_guard<std::mutex> lk(s.mu);
    s.map = DraftMap::Merge(snapshot, s.map, merged); // keeps what was typed since the snapshot
    s.onDisk = merged;
    return true;
}

// Saves `snapshot` and records the outcome. Called with the lock released.
void WriteOnWorker(StoreState& s, const std::string& path, const DraftMap& snapshot, bool finalWrite) {
    if (SaveOnWorker(s, path, snapshot, finalWrite)) {
        return;
    }
    LOG_WARN("DraftStore: could not save drafts to '%s'%s", path.c_str(), finalWrite ? "" : "; retrying later");
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.dirty) {
        s.dirty = true;
        s.firstUnsavedChange = Clock::now();
        s.lastChange = s.firstUnsavedChange;
    }
    s.notBefore = Clock::now() + kRetryAfterFailedWrite;
}

// The next time the worker should look again while a change is waiting.
Clock::time_point NextWakeLocked(const StoreState& s) {
    const Clock::time_point due = DraftWriteDueAt(s.lastChange, s.firstUnsavedChange);
    return due < s.notBefore ? s.notBefore : due;
}

void WorkerMain(const std::string& path) {
    StoreState& s = State();
    LoadOnWorker(s, path);
    for (;;) {
        DraftMap snapshot;
        bool finalWrite = false;
        bool readAgain = false;
        {
            std::unique_lock<std::mutex> lk(s.mu);
            for (;;) {
                if (s.stopRequested) {
                    break;
                }
                const Clock::time_point now = Clock::now();
                if (now >= s.notBefore && DraftWriteDue(s.dirty, s.lastChange, s.firstUnsavedChange, now)) {
                    break;
                }
                if (s.dirty) {
                    s.cv.wait_until(lk, NextWakeLocked(s)); // the save reads the file first
                } else if (!s.fileKnown) {
                    // Nothing to save, so no save will read the file: until it is known, draft commands are refused.
                    readAgain = s.cv.wait_for(lk, kRetryFirstRead) == std::cv_status::timeout;
                    if (readAgain) {
                        break;
                    }
                } else {
                    s.cv.wait(lk);
                }
            }
            if (s.stopRequested && !s.dirty) {
                return;
            }
            readAgain = readAgain && !s.stopRequested && !s.dirty;
            if (!readAgain) {
                finalWrite = s.stopRequested;
                snapshot = s.map;
                s.dirty = false;
            }
        }
        if (readAgain) {
            RetryFirstReadOnWorker(s, path);
            continue;
        }
        WriteOnWorker(s, path, snapshot, finalWrite);
        if (finalWrite) {
            return;
        }
    }
}

void WorkerEntry(const std::string& path) {
    try {
        WorkerMain(path);
    } catch (const std::exception& ex) {
        LOG_ERROR("DraftStore: worker stopped: %s", ex.what());
    } catch (...) {
        LOG_ERROR("DraftStore: worker stopped on an unknown exception");
    }
    StoreState& s = State();
    std::lock_guard<std::mutex> lk(s.mu);
    s.loaded = true;   // a worker that died while loading must not leave restores waiting forever
    s.running = false; // however it ended: a later Start may begin a new worker
}

} // namespace

std::string DefaultPath() { return ConfigManager::GetUserDataDirectory() + "smatchet_drafts.json"; }

void Start(const std::string& path) {
    StoreState& s = State();
    std::thread finished;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.running) {
            LOG_WARN("DraftStore: Start called while already running; ignored");
            return;
        }
        // A worker that ended on its own (it died) is still a joinable thread object: reap it first.
        finished = std::move(s.worker);
    }
    if (finished.joinable()) {
        finished.join();
    }
    if (path.empty()) {
        LOG_WARN("DraftStore: no drafts path; drafts stay in memory");
        return;
    }
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.running || s.worker.joinable()) {
        return; // another Start won while this one reaped the old worker (its worker may even have ended already)
    }
    s.stopRequested = false;
    s.loaded = false;
    s.fileKnown = false;
    s.onDisk.Clear();
    s.earlyErases.clear();
    s.notBefore = Clock::time_point{};
    try {
        s.worker = std::thread(WorkerEntry, path);
    } catch (const std::system_error& ex) {
        s.loaded = true;
        LOG_ERROR("DraftStore: could not start the worker (%s); drafts stay in memory", ex.what());
        return;
    }
    s.running = true;
}

void Stop() {
    StoreState& s = State();
    std::thread worker;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.worker.joinable()) {
            return;
        }
        // `running` is left to the worker: it clears it as its last act, so a Start that arrives while this
        // join is under way is refused instead of resetting stopRequested under the worker.
        s.stopRequested = true;
        worker = std::move(s.worker);
    }
    s.cv.notify_all();
    worker.join();
}

bool IsLoaded() {
    StoreState& s = State();
    std::lock_guard<std::mutex> lk(s.mu);
    return s.loaded;
}

bool Put(const std::string& surface, const std::string& scope, const std::string& text, const std::string& base) {
    StoreState& s = State();
    PutResult result = PutResult::Unchanged;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        const bool had = s.map.Contains(surface, scope);
        result = s.map.Put(surface, scope, text, base, NowUnixMs());
        // Not an early erase: a box emptied before the file was read never showed the saved draft, which stays.
        const bool changed =
            result == PutResult::Stored || ((result == PutResult::Erased || result == PutResult::Rejected) && had);
        if (!changed) {
            return result != PutResult::Rejected;
        }
        MarkChangedLocked(s);
    }
    s.cv.notify_one();
    return result != PutResult::Rejected;
}

bool Get(const std::string& surface, const std::string& scope, DraftEntry& out) {
    StoreState& s = State();
    std::lock_guard<std::mutex> lk(s.mu);
    return s.map.Get(surface, scope, out);
}

void Erase(const std::string& surface, const std::string& scope) {
    StoreState& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        EarlyErase early;
        early.Surface = surface;
        early.Scope = scope;
        const bool remembered = RememberEraseLocked(s, std::move(early));
        if (!s.map.Erase(surface, scope) && !remembered) {
            return;
        }
        MarkChangedLocked(s);
    }
    s.cv.notify_one();
}

std::map<std::string, std::string> GetAll(const std::string& scope, const std::vector<std::string>& surfaces) {
    std::map<std::string, std::string> out;
    StoreState& s = State();
    std::lock_guard<std::mutex> lk(s.mu);
    DraftEntry entry;
    for (const std::string& surface : surfaces) {
        if (s.map.Get(surface, scope, entry)) {
            out[surface] = std::move(entry.Text);
        }
    }
    return out;
}

void EraseAll(const std::string& scope, const std::vector<std::string>& surfaces) {
    StoreState& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        bool changed = false;
        for (const std::string& surface : surfaces) {
            EarlyErase early;
            early.Surface = surface;
            early.Scope = scope;
            const bool remembered = RememberEraseLocked(s, std::move(early));
            changed = s.map.Erase(surface, scope) || remembered || changed;
        }
        if (!changed) {
            return;
        }
        MarkChangedLocked(s);
    }
    s.cv.notify_one();
}

void EraseShown(const std::string& scope, const std::vector<std::string>& shown, const std::vector<std::string>& texts,
                const std::vector<std::string>& notes) {
    StoreState& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        bool changed = false;
        for (const std::string& surface : shown) {
            changed = s.map.Erase(surface, scope) || changed;
        }
        const bool textLeft = std::any_of(texts.begin(), texts.end(), [&s, &scope](const std::string& surface) {
            return s.map.Contains(surface, scope);
        });
        if (!textLeft) {
            for (const std::string& surface : notes) {
                changed = s.map.Erase(surface, scope) || changed;
            }
        }
        if (!changed) {
            return;
        }
        MarkChangedLocked(s);
    }
    s.cv.notify_one();
}

void EraseIfText(const std::string& surface, const std::string& scope, const std::string& text) {
    StoreState& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        EarlyErase early;
        early.Surface = surface;
        early.Scope = scope;
        early.Text = text;
        early.OnlyIfText = true;
        const bool remembered = RememberEraseLocked(s, std::move(early));
        if (!s.map.EraseIfText(surface, scope, text) && !remembered) {
            return;
        }
        MarkChangedLocked(s);
    }
    s.cv.notify_one();
}

void EraseSurface(const std::string& surface) {
    StoreState& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        EarlyErase early;
        early.Surface = surface;
        early.WholeSurface = true;
        const bool remembered = RememberEraseLocked(s, std::move(early));
        if (s.map.EraseSurface(surface) == 0 && !remembered) {
            return;
        }
        MarkChangedLocked(s);
    }
    s.cv.notify_one();
}

namespace {

// The file was read and the worker will write the next change. Caller holds the lock.
// `loaded` alone is not enough: it is also set when the file is there and could not be read.
bool ReadyLocked(const StoreState& s) { return s.running && !s.stopRequested && s.loaded && s.fileKnown; }

// Stores every row that has text, or none of them, and drops no other draft for it. None of the keys is in `map`.
PutIfNoneResult PutAllLocked(DraftMap& map, const std::string& scope, const DraftTexts& texts,
                             const DraftTexts& notes) {
    const std::int64_t now = NowUnixMs();
    PutIfNoneResult result = PutIfNoneResult::Stored;
    for (const DraftTexts* rows : {&texts, &notes}) {
        for (const auto& row : *rows) {
            if (row.second.empty() || result != PutIfNoneResult::Stored) {
                continue;
            }
            if (!map.HasRoomFor(row.first, scope, row.second)) {
                result = PutIfNoneResult::Full;
            } else if (map.Put(row.first, scope, row.second, std::string(), now) == PutResult::Rejected) {
                result = PutIfNoneResult::Rejected;
            }
        }
    }
    if (result != PutIfNoneResult::Stored) {
        for (const DraftTexts* rows : {&texts, &notes}) {
            for (const auto& row : *rows) {
                map.Erase(row.first, scope);
            }
        }
    }
    return result;
}

} // namespace

PutIfNoneResult PutIfNone(const std::string& scope, const DraftTexts& texts, const DraftTexts& notes) {
    StoreState& s = State();
    PutIfNoneResult result = PutIfNoneResult::Stored;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!ReadyLocked(s)) {
            return PutIfNoneResult::NotReady;
        }
        for (const auto& row : texts) {
            if (s.map.Contains(row.first, scope)) {
                return PutIfNoneResult::AlreadyKept;
            }
        }
        // With none of the texts kept, a note is left over from an earlier draft.
        bool changed = false;
        for (const auto& row : notes) {
            changed = s.map.Erase(row.first, scope) || changed;
        }
        result = PutAllLocked(s.map, scope, texts, notes);
        if (result != PutIfNoneResult::Stored && !changed) {
            return result;
        }
        MarkChangedLocked(s);
    }
    s.cv.notify_one();
    return result;
}

bool List(std::vector<DraftInfo>& out) {
    out.clear();
    StoreState& s = State();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!ReadyLocked(s)) {
        return false;
    }
    out.reserve(s.map.Size());
    s.map.ForEach([&out](const std::string& surface, const std::string& scope, const DraftEntry& entry) {
        DraftInfo info;
        info.Surface = surface;
        info.Scope = scope;
        info.TextBytes = entry.Text.size();
        info.UpdatedUnixMs = entry.UpdatedUnixMs;
        out.push_back(std::move(info));
    });
    return true;
}

void ResetForTests() {
    StoreState& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        const bool wasEmpty = s.map.Size() == 0;
        s.map.Clear();
        if (!s.running) {
            s.dirty = false; // or the next Start would have a save waiting that no test asked for
            return;
        }
        if (wasEmpty) {
            return;
        }
        MarkChangedLocked(s);
    }
    s.cv.notify_one();
}

} // namespace drafts
} // namespace smatchet
