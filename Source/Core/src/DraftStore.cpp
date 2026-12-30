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
#include "QuickCreateDraftKeys.h"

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
/// Windows that can each keep a new issue of their own at once. One more shares the first one's.
constexpr int kMaxWindows = 32;
/// While the Create issue window waits for the new issue of an ended window: how often the worker looks for one, and
/// how long it goes on, and keeps what it found on offer, after the window last asked.
constexpr std::chrono::seconds kLeftBehindCheck(2);
constexpr std::chrono::seconds kLeftBehindAskLasts(3);

/// An erase asked for before the drafts file could be read: the draft may be in the file.
struct EarlyErase {
    std::string Surface;
    std::string Scope;
    std::string Text;
    bool WholeSurface = false;
    bool OnlyIfText = false;
};

/// Which window this process is, and the locks that say so to the others. Worker only.
struct WindowSlot {
    int Index = 0;
    bool Locked = false; ///< false where the folder has no locks: nothing then tells which window has ended
    std::unique_ptr<persistence::FileLease> Own;
    /// The ended window's whose new issue is on offer here, until it was saved as this window's or the offer is over: a
    /// window that starts meanwhile takes another number, and would not find its draft.
    std::unique_ptr<persistence::FileLease> Offered;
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
    std::string leftBehindScope;              ///< the new issue on offer, of a window that has ended, or empty
    Clock::time_point leftBehindAskedUntil{}; ///< the Create issue window waits for one until then
    Clock::time_point nextLeftBehindCheck{};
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

// The scope of window `index`'s new issue in the drafts file. The first window has the name every version uses.
std::string WindowScopeInFile(int index) {
    const std::string scope = kQuickCreateScope;
    return index == 0 ? scope : scope + "." + std::to_string(index + 1);
}

// The same in this process, where kQuickCreateScope is this window's own: it changed places with the first one's.
std::string WindowScopeHere(const WindowSlot& slot, int index) {
    return WindowScopeInFile(index == slot.Index ? 0 : (index == 0 ? slot.Index : index));
}

std::string WindowLockPath(const std::string& path, int index) {
    return path + ".window" + std::to_string(index + 1) + ".lock";
}

bool KeepsNewIssue(const DraftMap& map, const std::string& scope) {
    const std::vector<std::string>& texts = QuickCreateTextSurfaces();
    return std::any_of(texts.begin(), texts.end(),
                       [&map, &scope](const std::string& surface) { return map.Contains(surface, scope); });
}

// Takes the first window number no running window holds.
WindowSlot TakeWindowSlot(const std::string& path) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - opens and locks one small file, on the draft store worker
    WindowSlot slot;
    std::unique_ptr<persistence::FileLease> lease;
    for (int index = 0; index < kMaxWindows; ++index) {
        persistence::FileLease::Result result = persistence::FileLease::TryAcquire(WindowLockPath(path, index), lease);
        // On Windows the lock file of a window that just ended refuses for a moment.
        for (int again = 0; again < 4 && result == persistence::FileLease::Result::Unavailable; ++again) {
            std::this_thread::sleep_for(kBusyFilePoll);
            result = persistence::FileLease::TryAcquire(WindowLockPath(path, index), lease);
        }
        if (result == persistence::FileLease::Result::Held) {
            slot.Index = index;
            slot.Locked = true;
            slot.Own = std::move(lease);
            return slot;
        }
        if (result == persistence::FileLease::Result::Unavailable) {
            break;
        }
    }
    LOG_WARN("DraftStore: no window lock beside '%s'; the unsent new issue is shared with the first window",
             path.c_str());
    return slot;
}

// `out` gets the drafts as this process names them (WindowScopeHere).
FileRead ReadDraftFile(const std::string& path, const WindowSlot& slot, DraftMap& out) {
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
    out.SwapScopes(WindowScopeInFile(0), WindowScopeInFile(slot.Index));
    return FileRead::Read;
}

bool StopRequested(StoreState& s) {
    std::lock_guard<std::mutex> lk(s.mu);
    return s.stopRequested;
}

// Reads the file, waiting a moment for one that is held by another program.
FileRead ReadDraftFileWaiting(StoreState& s, const std::string& path, const WindowSlot& slot, bool evenWhenStopping,
                              DraftMap& out) {
    const Clock::time_point deadline = Clock::now() + kBusyFileWait;
    for (;;) {
        const FileRead read = ReadDraftFile(path, slot, out);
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

void LoadOnWorker(StoreState& s, const std::string& path, const WindowSlot& slot) {
    DraftMap disk(s.map.Limits());
    const FileRead read = ReadDraftFileWaiting(s, path, slot, false, disk);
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
void RetryFirstReadOnWorker(StoreState& s, const std::string& path, const WindowSlot& slot) {
    std::unique_ptr<persistence::FileLease> lease; // without it, another instance could be replacing the file now
    if (persistence::FileLease::TryAcquire(path + ".lock", lease) == persistence::FileLease::Result::InUse) {
        return;
    }
    DraftMap disk(s.map.Limits());
    if (ReadDraftFile(path, slot, disk) == FileRead::Unreadable) {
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
bool SaveOnWorker(StoreState& s, const std::string& path, const WindowSlot& slot, DraftMap snapshot, bool finalWrite) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 10ms - read, merge and atomically replace one small file, on the worker
    std::unique_ptr<persistence::FileLease> lease;
    if (!LockDraftFile(path, lease)) {
        LOG_WARN("DraftStore: another window is still saving '%s'", path.c_str());
        if (!finalWrite) {
            return false;
        }
    }
    DraftMap disk(snapshot.Limits());
    const FileRead read = ReadDraftFileWaiting(s, path, slot, finalWrite, disk);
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
    if (!alreadyThere) {
        DraftMap image = merged;
        image.SwapScopes(WindowScopeInFile(0), WindowScopeInFile(slot.Index));
        if (!ConfigManager::AtomicWriteTextFile(path, image.ToJson())) {
            return false;
        }
    }
    std::lock_guard<std::mutex> lk(s.mu);
    s.map = DraftMap::Merge(snapshot, s.map, merged); // keeps what was typed since the snapshot
    s.onDisk = merged;
    return true;
}

// Saves `snapshot` and records the outcome. Called with the lock released.
bool WriteOnWorker(StoreState& s, const std::string& path, const WindowSlot& slot, const DraftMap& snapshot,
                   bool finalWrite) {
    if (SaveOnWorker(s, path, slot, snapshot, finalWrite)) {
        return true;
    }
    LOG_WARN("DraftStore: could not save drafts to '%s'%s", path.c_str(), finalWrite ? "" : "; retrying later");
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.dirty) {
        s.dirty = true;
        s.firstUnsavedChange = Clock::now();
        s.lastChange = s.firstUnsavedChange;
    }
    s.notBefore = Clock::now() + kRetryAfterFailedWrite;
    return false;
}

enum class Offer {
    Made,
    NothingLeft, ///< that window still runs, or sent its issue
    NotNow       ///< its last text cannot be read now: neither can that of any other window
};

// Puts the new issue of window `index` on offer if that window has ended. Called with the lock released.
Offer OfferLeftBehindOnWorker(StoreState& s, const std::string& path, WindowSlot& slot, int index) {
    std::unique_ptr<persistence::FileLease> lease;
    if (persistence::FileLease::TryAcquire(WindowLockPath(path, index), lease) !=
        persistence::FileLease::Result::Held) {
        return Offer::NothingLeft;
    }
    DraftMap known;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        known = s.map;
    }
    if (!SaveOnWorker(s, path, slot, known, false)) { // brings in what that window saved last
        return Offer::NotNow;
    }
    const std::string scope = WindowScopeHere(slot, index);
    std::lock_guard<std::mutex> lk(s.mu);
    if (!KeepsNewIssue(s.map, scope)) {
        return Offer::NothingLeft;
    }
    slot.Offered = std::move(lease);
    s.leftBehindScope = scope;
    return Offer::Made;
}

// Looks for the new issue of a window that has ended, or takes back an offer nobody waits for any more. Called with the
// lock released.
void LeftBehindOnWorker(StoreState& s, const std::string& path, WindowSlot& slot) {
    std::unique_ptr<persistence::FileLease> over; // closes its file after the mutex is free: the UI waits for that
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.leftBehindScope.empty()) {
            s.leftBehindScope.clear();
            over = std::move(slot.Offered);
            return;
        }
        s.nextLeftBehindCheck = Clock::now() + kLeftBehindCheck;
    }
    if (slot.Offered) {
        return; // taken, and not saved as this window's own yet
    }
    DraftMap disk(s.map.Limits());
    if (ReadDraftFile(path, slot, disk) != FileRead::Read) {
        return;
    }
    for (int index = 0; index < kMaxWindows && !StopRequested(s); ++index) {
        if (index != slot.Index && KeepsNewIssue(disk, WindowScopeHere(slot, index)) &&
            OfferLeftBehindOnWorker(s, path, slot, index) != Offer::NothingLeft) {
            return;
        }
    }
}

// The next time the worker should look again while a change is waiting.
Clock::time_point NextWakeLocked(const StoreState& s) {
    const Clock::time_point due = DraftWriteDueAt(s.lastChange, s.firstUnsavedChange);
    return due < s.notBefore ? s.notBefore : due;
}

enum class Work {
    Stop,
    Save,
    FirstRead, ///< try again to read the file that could not be read at the start
    LeftBehind ///< LeftBehindOnWorker
};

// Whether LeftBehindOnWorker has something to do at `now`; if not, `wake` is when it will, unless that is never.
bool LeftBehindDueLocked(const StoreState& s, const WindowSlot& slot, Clock::time_point now, Clock::time_point& wake) {
    const bool asked = now < s.leftBehindAskedUntil;
    if (!s.leftBehindScope.empty()) {
        wake = s.leftBehindAskedUntil;
        return !asked;
    }
    if (!asked || !slot.Locked) {
        return false;
    }
    wake = s.nextLeftBehindCheck;
    return now >= s.nextLeftBehindCheck;
}

// Waits until there is something to do.
Work NextWork(StoreState& s, const WindowSlot& slot, std::unique_lock<std::mutex>& lk) {
    for (;;) {
        if (s.stopRequested) {
            return s.dirty ? Work::Save : Work::Stop;
        }
        const Clock::time_point now = Clock::now();
        if (now >= s.notBefore && DraftWriteDue(s.dirty, s.lastChange, s.firstUnsavedChange, now)) {
            return Work::Save;
        }
        if (!s.dirty && !s.fileKnown) {
            // Nothing to save, so no save will read the file: until it is known, draft commands are refused.
            const bool timeout = s.cv.wait_for(lk, kRetryFirstRead) == std::cv_status::timeout;
            if (timeout && !s.stopRequested && !s.dirty) {
                return Work::FirstRead;
            }
            continue;
        }
        Clock::time_point wake{};
        if (s.fileKnown && LeftBehindDueLocked(s, slot, now, wake)) {
            return Work::LeftBehind;
        }
        if (s.dirty) {
            const Clock::time_point due = NextWakeLocked(s); // the save reads the file first
            wake = wake == Clock::time_point{} ? due
                                               : (std::min)(wake, due); // in parentheses: windows.h may define a macro
        }
        if (wake == Clock::time_point{}) {
            s.cv.wait(lk);
        } else {
            s.cv.wait_until(lk, wake);
        }
    }
}

void WorkerMain(const std::string& path) {
    StoreState& s = State();
    WindowSlot slot = TakeWindowSlot(path); // until this function returns: after the last save
    LoadOnWorker(s, path, slot);
    for (;;) {
        Work work = Work::Stop;
        DraftMap snapshot;
        bool finalWrite = false;
        bool nothingOffered = false;
        {
            std::unique_lock<std::mutex> lk(s.mu);
            work = NextWork(s, slot, lk);
            if (work == Work::Save) {
                finalWrite = s.stopRequested;
                nothingOffered = s.leftBehindScope.empty();
                snapshot = s.map;
                s.dirty = false;
            }
        }
        switch (work) {
        case Work::Stop:
            return;
        case Work::FirstRead:
            RetryFirstReadOnWorker(s, path, slot);
            break;
        case Work::LeftBehind:
            LeftBehindOnWorker(s, path, slot);
            break;
        case Work::Save:
            if (WriteOnWorker(s, path, slot, snapshot, finalWrite) && nothingOffered) {
                slot.Offered.reset(); // it was taken, and the file has it as this window's own now
            }
            if (finalWrite) {
                return;
            }
            break;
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
    s.leftBehindScope.clear();
    s.leftBehindAskedUntil = Clock::time_point{};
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

bool ListTexts(const std::string& surface, std::vector<std::string>& texts) {
    texts.clear();
    StoreState& s = State();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!ReadyLocked(s)) {
        return false;
    }
    s.map.ForEach([&surface, &texts](const std::string& kept, const std::string&, const DraftEntry& entry) {
        if (kept == surface) {
            texts.push_back(entry.Text);
        }
    });
    return true;
}

bool TakeLeftBehindNewIssue() {
    StoreState& s = State();
    bool taken = false;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!ReadyLocked(s) || KeepsNewIssue(s.map, kQuickCreateScope)) {
            return false;
        }
        const Clock::time_point now = Clock::now();
        const bool alreadyAsked = now < s.leftBehindAskedUntil;
        if (!s.leftBehindScope.empty()) {
            s.map.EraseScope(kQuickCreateScope); // a note without its text
            s.map.SwapScopes(s.leftBehindScope, kQuickCreateScope);
            s.leftBehindScope.clear();
            s.leftBehindAskedUntil = Clock::time_point{};
            MarkChangedLocked(s);
            taken = true;
        } else {
            s.leftBehindAskedUntil = now + kLeftBehindAskLasts;
            if (alreadyAsked) {
                return false; // the worker is looking
            }
            s.nextLeftBehindCheck = now;
        }
    }
    s.cv.notify_one();
    return taken;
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
