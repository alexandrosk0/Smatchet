// Win32FileDropTarget.cpp — see Win32FileDropTarget.h. Plan input-ux-w3-attachments-drop-paste, contract 20.
//
// Trust boundary: the dragged data object belongs to another process. The target asks which of three formats the
// object offers (CF_HDROP, UniformResourceLocatorW, CF_UNICODETEXT) and never calls GetData while hovering; at the drop
// it calls GetData once, releases the medium on every path, and uses it only as a non-null TYMED_HGLOBAL. A file list
// is refused before locking when oversized, parsed with the clipboard reader's bounded CF_HDROP parser (a UTF-16 list
// only), capped in entry count and path length, and answered with copy only (so the source never deletes the original).
// A text block is decoded by the bounded UTF-16 decoder (droptext::DecodeUtf16TextBlock), answered with copy, else
// link, never move. The target opens no file: staging classifies every path before any use. What a hover or a drop
// answers, and which call it makes into the file-drop seam, is decided by droptext::DecideHover / DecideDrop (tested
// without Windows).

#include "Win32FileDropTarget.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h> // DROPFILES

#include "Logger.h"
#include "ClipboardImagePure.h"
#include "DroppedTextPure.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <utility>

namespace smatchet {

namespace {

static_assert(sizeof(DROPFILES) == 20, "the shared CF_HDROP parser assumes the 20-byte DROPFILES header");
static_assert(offsetof(DROPFILES, fWide) == 16, "the shared CF_HDROP parser reads fWide at offset 16");

/// Entries read from one drop at most; a larger drop takes its first kMaxDropPaths files.
constexpr std::size_t kMaxDropPaths = 256;
/// The largest block taken at all: the header plus kMaxDropPaths entries of the longest path the parser reads,
/// each with its terminator, plus the list terminator (about 16.8 MB). Refused before it is locked.
constexpr std::size_t kMaxDropBlockBytes =
    sizeof(DROPFILES) + kMaxDropPaths * (clipboard::kMaxDropPathChars + 1u) * 2u + 2u;

/// A GetData slower than this is logged: the UI thread was blocked on the drag source for that long.
constexpr ULONGLONG kSlowGetDataMs = 100;

static_assert(static_cast<std::uint32_t>(DROPEFFECT_COPY) == droptext::kEffectCopy &&
                  static_cast<std::uint32_t>(DROPEFFECT_MOVE) == droptext::kEffectMove &&
                  static_cast<std::uint32_t>(DROPEFFECT_LINK) == droptext::kEffectLink,
              "droptext's effect bits are the OLE DROPEFFECT bits");

/// The effects droptext knows; DROPEFFECT_SCROLL and anything else a source sets is not part of the decision.
constexpr DWORD kKnownEffects = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;

std::uint32_t ToCoreEffects(DWORD effects) { return static_cast<std::uint32_t>(effects & kKnownEffects); }

/// The registered clipboard format browsers use for a dragged link: one UTF-16 URL.
CLIPFORMAT UrlWFormat() {
    static const CLIPFORMAT format = static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(L"UniformResourceLocatorW"));
    return format;
}

bool Offers(IDataObject* data, CLIPFORMAT clipFormat) {
    if (data == nullptr || clipFormat == 0) {
        return false;
    }
    FORMATETC format = {clipFormat, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return data->QueryGetData(&format) == S_OK;
}

/// What a data object offers, asked with QueryGetData only (no data is read).
struct Offer {
    droptext::DropKind Kind = droptext::DropKind::None;
    bool HasUrlW = false;
    bool HasUnicodeText = false;
};

Offer ClassifyOffer(IDataObject* data) {
    Offer offer;
    const bool files = Offers(data, static_cast<CLIPFORMAT>(CF_HDROP));
    if (!files) {
        offer.HasUrlW = Offers(data, UrlWFormat());
        offer.HasUnicodeText = !offer.HasUrlW && Offers(data, static_cast<CLIPFORMAT>(CF_UNICODETEXT));
    }
    offer.Kind = droptext::ChooseDropKind(files, offer.HasUrlW, offer.HasUnicodeText);
    return offer;
}

bool (*g_elevationCheckOverride)() = nullptr;

bool ProcessIsElevated() {
    if (g_elevationCheckOverride != nullptr) {
        return g_elevationCheckOverride();
    }
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elevation = {};
    DWORD returned = 0;
    const BOOL ok = ::GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &returned);
    ::CloseHandle(token);
    return ok != FALSE && elevation.TokenIsElevated != 0;
}

/// Releases a STGMEDIUM on every exit path of Drop.
class StgMediumGuard {
  public:
    explicit StgMediumGuard(STGMEDIUM& medium) : medium_(medium) {}
    ~StgMediumGuard() { ::ReleaseStgMedium(&medium_); }
    StgMediumGuard(const StgMediumGuard&) = delete;
    StgMediumGuard& operator=(const StgMediumGuard&) = delete;

  private:
    STGMEDIUM& medium_;
};

/// Holds GlobalLock on a block for one scope.
class GlobalLockGuard {
  public:
    explicit GlobalLockGuard(HGLOBAL block) : block_(block), bytes_(::GlobalLock(block)) {}
    ~GlobalLockGuard() {
        if (bytes_ != nullptr) {
            ::GlobalUnlock(block_);
        }
    }
    GlobalLockGuard(const GlobalLockGuard&) = delete;
    GlobalLockGuard& operator=(const GlobalLockGuard&) = delete;
    const void* Bytes() const { return bytes_; }

  private:
    HGLOBAL block_;
    const void* bytes_;
};

/// Reads the dropped paths from the block another process built: refused before it is locked when larger than
/// the cap, then parsed by the shared bounded CF_HDROP parser (never DragQueryFileW, which neither bound-checks
/// the block nor walks it in linear time). Empty when the block is refused or malformed; each case is logged.
std::vector<std::string> ReadDroppedPaths(HGLOBAL block) {
    const SIZE_T size = ::GlobalSize(block);
    if (size == 0 || size > kMaxDropBlockBytes) {
        LOG_WARN("file drop: the dragged file list is empty or too large (%zu bytes); nothing taken",
                 static_cast<std::size_t>(size));
        return std::vector<std::string>();
    }
    GlobalLockGuard lock(block);
    if (lock.Bytes() == nullptr) {
        return std::vector<std::string>();
    }
    clipboard::DropFilesParse parsed =
        clipboard::ParseDropFilesBlock(static_cast<const unsigned char*>(lock.Bytes()), static_cast<std::size_t>(size),
                                       kMaxDropPaths, clipboard::kMaxDropPathChars, /*truncateExtra=*/true);
    if (!parsed.Ok) {
        LOG_WARN("file drop: the dragged file list was refused (%s); nothing taken", parsed.Error.c_str());
        return std::vector<std::string>();
    }
    if (parsed.Listed > kMaxDropPaths) {
        LOG_INFO("file drop: %zu files dropped; the first %zu are read", parsed.Listed, kMaxDropPaths);
    }
    if (parsed.Skipped > 0) {
        LOG_INFO("file drop: %zu dropped path(s) skipped (too long or not valid UTF-16)", parsed.Skipped);
    }
    return std::move(parsed.PathsUtf8);
}

class FileDropTarget final : public IDropTarget {
  public:
    FileDropTarget(HWND hwnd, FileDropTargetSink sink)
        : hwnd_(hwnd), threadId_(::GetCurrentThreadId()), sink_(std::move(sink)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (::IsEqualIID(riid, IID_IUnknown) || ::IsEqualIID(riid, IID_IDropTarget)) {
            *object = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(::InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG left = ::InterlockedDecrement(&refs_);
        if (left == 0) {
            delete this;
        }
        return static_cast<ULONG>(left);
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD /*keyState*/, POINTL pt, DWORD* effect) override {
        if (effect == nullptr) {
            return E_INVALIDARG;
        }
        if (!OnOwnerThread()) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        return Guarded("drag enter", effect, [&]() {
            overPosted_ = false; // an earlier drag always ended; this is a new one
            kind_ = ClassifyOffer(data).Kind;
            return Hover(pt, effect);
        });
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD /*keyState*/, POINTL pt, DWORD* effect) override {
        if (effect == nullptr) {
            return E_INVALIDARG;
        }
        if (!OnOwnerThread()) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        return Guarded("drag over", effect, [&]() { return Hover(pt, effect); });
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (!OnOwnerThread()) {
            return S_OK;
        }
        // A text drag made no call into the file seam, so it ends none; a file drag and a drag with no kind end with a
        // Leave.
        const bool endsFileHover = kind_ != droptext::DropKind::Text;
        kind_ = droptext::DropKind::None;
        overPosted_ = false;
        return Guarded("drag leave", nullptr, [&]() {
            if (endsFileHover) {
                CallLeave();
            }
            return S_OK;
        });
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD /*keyState*/, POINTL pt, DWORD* effect) override {
        if (effect == nullptr) {
            return E_INVALIDARG;
        }
        const DWORD offered = *effect;
        *effect = DROPEFFECT_NONE;
        if (!OnOwnerThread()) {
            return S_OK;
        }
        // OLE sends no DragLeave after Drop, so the hover ends here on every exit path: with a Leave when the decision
        // says so, and also when this drag posted a hover point (the kind can differ between enter and drop).
        const bool hoverPosted = overPosted_;
        kind_ = droptext::DropKind::None;
        overPosted_ = false;
        droptext::DropDecision decision;
        decision.SeamAfter = droptext::FileSeamCall::Leave; // the safe end if classifying throws
        Guarded("drop", effect, [&]() {
            const Offer offer =
                ClassifyOffer(data); // again: a drop may arrive with no enter, and the source may have changed
            decision = droptext::DecideDrop(offer.Kind, ToCoreEffects(offered), TextAcceptable());
            if (decision.Read == droptext::DropRead::Files) {
                std::vector<std::string> paths = TakePaths(data);
                if (!paths.empty() && sink_.Drop) {
                    float x = 0.0f;
                    float y = 0.0f;
                    ToClient(pt, x, y);
                    *effect = static_cast<DWORD>(decision.Effect);
                    sink_.Drop(std::move(paths), x, y);
                }
            } else if (decision.Read == droptext::DropRead::Text) {
                TakeText(data, offer, decision.Effect, effect);
            }
            return S_OK;
        });
        return Guarded("drop leave", nullptr, [&]() {
            if (decision.SeamAfter == droptext::FileSeamCall::Leave || hoverPosted) {
                CallLeave();
            }
            return S_OK;
        });
    }

  private:
    bool OnOwnerThread() const { return ::GetCurrentThreadId() == threadId_; }

    /// Runs one IDropTarget step so that no exception crosses the COM boundary back into the source's
    /// DoDragDrop: a throw is logged, answers no effect, and the call still returns S_OK.
    template <typename Step> static HRESULT Guarded(const char* what, DWORD* effect, Step&& step) {
        try {
            return step();
        } catch (const std::exception& e) {
            LOG_WARN("file drop: %s failed (%s)", what, e.what());
        } catch (...) {
            LOG_WARN("file drop: %s failed (unknown exception)", what);
        }
        if (effect != nullptr) {
            *effect = DROPEFFECT_NONE;
        }
        return S_OK;
    }

    /// The text slot can take a drop right now (a Text sink is set and the host does not block it).
    bool TextAcceptable() const { return sink_.Text && !(sink_.TextBlocked && sink_.TextBlocked()); }

    HRESULT Hover(POINTL pt, DWORD* effect) {
        const droptext::HoverDecision decision = droptext::DecideHover(kind_, ToCoreEffects(*effect), TextAcceptable());
        *effect = static_cast<DWORD>(decision.Effect);
        if (decision.Seam == droptext::FileSeamCall::Over) {
            overPosted_ = true;
            if (sink_.Over) {
                float x = 0.0f;
                float y = 0.0f;
                ToClient(pt, x, y);
                sink_.Over(x, y);
            }
        } else if (decision.Seam == droptext::FileSeamCall::Leave) {
            CallLeave();
        }
        return S_OK;
    }

    void ToClient(POINTL pt, float& x, float& y) const {
        POINT p = {pt.x, pt.y};
        ::ScreenToClient(hwnd_, &p);
        x = static_cast<float>(p.x);
        y = static_cast<float>(p.y);
    }

    void CallLeave() {
        if (sink_.Leave) {
            sink_.Leave();
        }
    }

    static std::vector<std::string> TakePaths(IDataObject* data) {
        FORMATETC format = {CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium = {};
        // A call into the source process on the UI thread, which the OLE protocol requires at a drop.
        // est-latency: one OLE round trip, a few ms for a plain folder; unbounded for a zip folder, a cloud
        // placeholder or a hung source.
        const ULONGLONG started = ::GetTickCount64();
        const HRESULT got = data->GetData(&format, &medium);
        const ULONGLONG tookMs = ::GetTickCount64() - started;
        if (tookMs > kSlowGetDataMs) {
            LOG_WARN("file drop: the drag source took %llu ms to hand over the file list",
                     static_cast<unsigned long long>(tookMs));
        }
        if (FAILED(got)) {
            return std::vector<std::string>();
        }
        StgMediumGuard guard(medium);
        if (medium.tymed != TYMED_HGLOBAL || medium.hGlobal == nullptr) {
            LOG_WARN("file drop: the dragged data held no file list (tymed=%lu)",
                     static_cast<unsigned long>(medium.tymed));
            return std::vector<std::string>();
        }
        return ReadDroppedPaths(medium.hGlobal);
    }

    /// Takes the text of a text drop with one GetData and hands it to the sink. Answers `answer` only when the sink got
    /// text.
    void TakeText(IDataObject* data, const Offer& offer, std::uint32_t answer, DWORD* effect) {
        const droptext::TextFormat textFormat = droptext::ChooseTextFormat(offer.HasUrlW, offer.HasUnicodeText);
        if (textFormat == droptext::TextFormat::None) {
            return;
        }
        const CLIPFORMAT clipFormat =
            textFormat == droptext::TextFormat::UrlW ? UrlWFormat() : static_cast<CLIPFORMAT>(CF_UNICODETEXT);
        FORMATETC format = {clipFormat, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium = {};
        // A call into the source process on the UI thread, which the OLE protocol requires at a drop.
        // est-latency: one OLE round trip; a browser or chat client hands a link over from memory, a hung source
        // blocks.
        const ULONGLONG started = ::GetTickCount64();
        const HRESULT got = data->GetData(&format, &medium);
        const ULONGLONG tookMs = ::GetTickCount64() - started;
        if (tookMs > kSlowGetDataMs) {
            LOG_WARN("text drop: the drag source took %llu ms to hand over the text",
                     static_cast<unsigned long long>(tookMs));
        }
        if (FAILED(got)) {
            return;
        }
        StgMediumGuard guard(medium);
        if (medium.tymed != TYMED_HGLOBAL || medium.hGlobal == nullptr) {
            LOG_WARN("text drop: the dragged data held no text block (tymed=%lu)",
                     static_cast<unsigned long>(medium.tymed));
            return;
        }
        const SIZE_T size = ::GlobalSize(medium.hGlobal);
        if (size == 0) {
            LOG_WARN("text drop: the dragged text block is empty; nothing taken");
            return;
        }
        std::string utf8;
        bool truncated = false;
        {
            GlobalLockGuard lock(medium.hGlobal);
            if (lock.Bytes() == nullptr) {
                return;
            }
            // The real size: the decoder reads at most its own cap from the block and judges the cap, a surrogate the
            // cap cut in half and truncation only when it sees the block's full size.
            if (!droptext::DecodeUtf16TextBlock(static_cast<const unsigned char*>(lock.Bytes()),
                                                static_cast<std::size_t>(size), utf8, truncated)) {
                LOG_WARN("text drop: the dragged text was refused (not valid UTF-16, %zu bytes); nothing taken",
                         static_cast<std::size_t>(size));
                return;
            }
        }
        if (utf8.empty()) {
            LOG_INFO("text drop: the dragged text block held no text (%zu bytes); nothing taken",
                     static_cast<std::size_t>(size));
            return;
        }
        *effect = static_cast<DWORD>(answer);
        sink_.Text(std::move(utf8), truncated);
    }

    LONG refs_ = 1;
    HWND hwnd_;
    DWORD threadId_;
    FileDropTargetSink sink_;
    droptext::DropKind kind_ = droptext::DropKind::None; // the kind offered at enter; the drop classifies again
    bool overPosted_ = false; // a hover point went to the file seam during this drag, so a Leave must end it
};

struct Installed {
    HWND Hwnd = nullptr;
    FileDropTarget* Target = nullptr;
    bool AcceptedFilesBefore = false;
    DWORD ThreadId = 0; // OleUninitialize must run on the thread that called OleInitialize
};

// One standalone window; a small list keeps the bookkeeping honest if a host ever has two.
std::vector<Installed>& InstalledTargets() {
    static std::vector<Installed> installed;
    return installed;
}

Installed* FindInstalled(HWND hwnd) {
    for (Installed& entry : InstalledTargets()) {
        if (entry.Hwnd == hwnd) {
            return &entry;
        }
    }
    return nullptr;
}

} // namespace

bool InstallFileDropTarget(void* nativeWindow, FileDropTargetSink sink) {
    HWND hwnd = static_cast<HWND>(nativeWindow);
    if (hwnd == nullptr || !::IsWindow(hwnd)) {
        return false;
    }
    if (FindInstalled(hwnd) != nullptr) {
        LOG_INFO("file drop: drop target already installed on this window; keeping the existing one");
        return false;
    }
    if (ProcessIsElevated()) {
        // OLE drag and drop does not cross integrity levels, while GLFW's WM_DROPFILES path does.
        LOG_INFO("file drop: elevated process — keeping the GLFW drop path, no hover outline");
        return false;
    }
    const HRESULT init = ::OleInitialize(nullptr);
    if (FAILED(init)) {
        LOG_INFO("file drop: OleInitialize failed hr=0x%08lx — keeping the GLFW drop path, no hover outline",
                 static_cast<unsigned long>(init));
        return false;
    }
    // A COM object: its own Release frees it (delete this).
    FileDropTarget* target = new FileDropTarget(hwnd, std::move(sink)); // C-ABI handle
    const HRESULT reg = ::RegisterDragDrop(hwnd, target);
    if (FAILED(reg)) {
        target->Release();
        ::OleUninitialize();
        LOG_INFO("file drop: RegisterDragDrop failed hr=0x%08lx — keeping the GLFW drop path, no hover outline",
                 static_cast<unsigned long>(reg));
        return false;
    }
    Installed entry;
    entry.Hwnd = hwnd;
    entry.Target = target; // our reference; RegisterDragDrop holds its own
    entry.AcceptedFilesBefore = (::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_ACCEPTFILES) != 0;
    entry.ThreadId = ::GetCurrentThreadId();
    ::DragAcceptFiles(hwnd, FALSE); // one drop, one delivery
    InstalledTargets().push_back(entry);
    LOG_INFO("file drop: OLE drop target installed (drop zones outline while a file is held over the window)");
    return true;
}

void RemoveFileDropTarget(void* nativeWindow) {
    HWND hwnd = static_cast<HWND>(nativeWindow);
    std::vector<Installed>& installed = InstalledTargets();
    for (std::size_t i = 0; i < installed.size(); ++i) {
        if (installed[i].Hwnd != hwnd) {
            continue;
        }
        if (installed[i].ThreadId != ::GetCurrentThreadId()) {
            LOG_WARN("file drop: drop target removal called off the thread that installed it; left installed");
            return;
        }
        const Installed entry = installed[i];
        installed.erase(installed.begin() + static_cast<std::ptrdiff_t>(i));
        if (::IsWindow(hwnd)) {
            ::RevokeDragDrop(hwnd);
            if (entry.AcceptedFilesBefore) {
                ::DragAcceptFiles(hwnd, TRUE);
            }
        } else {
            // The window went first, against the contract: OLE keeps the reference RegisterDragDrop took.
            LOG_WARN("file drop: drop target removed after its window was destroyed; its registration leaks");
        }
        entry.Target->Release();
        ::OleUninitialize();
        return;
    }
}

bool FileDropTargetActive() { return !InstalledTargets().empty(); }

void* FileDropTargetForTests(void* nativeWindow) {
    Installed* entry = FindInstalled(static_cast<HWND>(nativeWindow));
    return entry != nullptr ? static_cast<IDropTarget*>(entry->Target) : nullptr;
}

void SetFileDropElevationCheckForTests(bool (*isElevated)()) { g_elevationCheckOverride = isElevated; }

} // namespace smatchet

#else // !_WIN32 — no OLE: nothing is installed and the host keeps its GLFW drop path.

namespace smatchet {

bool InstallFileDropTarget(void* /*nativeWindow*/, FileDropTargetSink /*sink*/) { return false; }

void RemoveFileDropTarget(void* /*nativeWindow*/) {}

bool FileDropTargetActive() { return false; }

void* FileDropTargetForTests(void* /*nativeWindow*/) { return nullptr; }

void SetFileDropElevationCheckForTests(bool (* /*isElevated*/)()) {}

} // namespace smatchet

#endif
