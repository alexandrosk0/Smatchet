// Win32FileDropTarget.test.cpp — bucket-A coverage for the standalone window's OLE drop target
// (Win32FileDropTarget.h; plan input-ux-w3-attachments-drop-paste, contract 20, slice S6b).
//
// Windows only; the file is empty elsewhere. No real drag: each case drives the registered IDropTarget
// directly with a synthetic IDataObject whose STGMEDIUM carries a counting pUnkForRelease, so the test
// sees every GetData call and every medium release. Each case runs on its own std::thread with a hidden
// window, so OleInitialize meets a fresh thread whatever apartment a sibling test left on doctest's main
// thread.

#if defined(_WIN32)

#include "Win32FileDropTarget.h"

#include <doctest/doctest.h>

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

#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

void RunOnFreshThread(const std::function<void()>& body) {
    std::thread worker(body);
    worker.join();
}

/// A hidden top-level window that accepts WM_DROPFILES, as a GLFW window does.
struct HiddenWindow {
    HWND Hwnd = nullptr;
    HiddenWindow() {
        Hwnd = ::CreateWindowExW(WS_EX_ACCEPTFILES, L"STATIC", L"drop-target-test", WS_OVERLAPPED, 100, 100, 320, 240,
                                 nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
    }
    ~HiddenWindow() {
        if (Hwnd != nullptr) {
            ::DestroyWindow(Hwnd);
        }
    }
    bool AcceptsFiles() const { return (::GetWindowLongPtrW(Hwnd, GWL_EXSTYLE) & WS_EX_ACCEPTFILES) != 0; }
    POINTL ScreenPoint(int clientX, int clientY) const {
        POINT p = {clientX, clientY};
        ::ClientToScreen(Hwnd, &p);
        POINTL out = {p.x, p.y};
        return out;
    }
};

/// Records what the target handed the seam.
struct SinkLog {
    int Drops = 0;
    int Overs = 0;
    int Leaves = 0;
    std::vector<std::string> LastPaths;
    float LastX = -1.0f;
    float LastY = -1.0f;
    bool WithText = true;       // false: the sink has no Text member, as a host from before the text drop has none
    bool TextIsBlocked = false; // what TextBlocked answers
    std::vector<std::string> Texts;
    bool LastTruncated = false;

    smatchet::FileDropTargetSink Sink() {
        smatchet::FileDropTargetSink sink;
        sink.Drop = [this](std::vector<std::string> paths, float x, float y) {
            ++Drops;
            LastPaths = std::move(paths);
            LastX = x;
            LastY = y;
        };
        sink.Over = [this](float x, float y) {
            ++Overs;
            LastX = x;
            LastY = y;
        };
        sink.Leave = [this]() { ++Leaves; };
        if (WithText) {
            sink.Text = [this](std::string text, bool truncated) {
                Texts.push_back(std::move(text));
                LastTruncated = truncated;
            };
            sink.TextBlocked = [this]() { return TextIsBlocked; };
        }
        return sink;
    }
};

/// pUnkForRelease: counts the Release that ReleaseStgMedium makes instead of freeing the storage.
class CountingReleaser final : public IUnknown {
  public:
    int Releases = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (::IsEqualIID(riid, IID_IUnknown)) {
            *object = this;
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        ++Releases;
        return 1;
    }
};

/// Builds a CF_HDROP block. `terminate` false drops the list's final empty entry (a truncated block).
HGLOBAL MakeHdrop(const std::vector<std::wstring>& files, bool terminate = true, DWORD listOffset = 0) {
    std::vector<wchar_t> list;
    for (const std::wstring& f : files) {
        list.insert(list.end(), f.begin(), f.end());
        list.push_back(L'\0');
    }
    if (terminate) {
        list.push_back(L'\0');
    }
    const std::size_t bytes = sizeof(DROPFILES) + list.size() * sizeof(wchar_t);
    HGLOBAL block = ::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (block == nullptr) {
        return nullptr;
    }
    unsigned char* p = static_cast<unsigned char*>(::GlobalLock(block));
    DROPFILES header = {};
    header.pFiles = listOffset != 0 ? listOffset : static_cast<DWORD>(sizeof(DROPFILES));
    header.fWide = TRUE;
    std::memcpy(p, &header, sizeof(header));
    if (!list.empty()) {
        std::memcpy(p + sizeof(DROPFILES), list.data(), list.size() * sizeof(wchar_t));
    }
    ::GlobalUnlock(block);
    return block;
}

/// The UTF-16 units of a wide string.
std::vector<std::uint16_t> Utf16(const std::wstring& text) {
    return std::vector<std::uint16_t>(text.begin(), text.end());
}

/// A UTF-16 text block: `units`, then a terminating NUL when `terminate`, zero-padded to at least `minBytes`.
HGLOBAL MakeUtf16Block(const std::vector<std::uint16_t>& units, bool terminate = true, std::size_t minBytes = 0) {
    std::size_t bytes = (units.size() + (terminate ? 1u : 0u)) * sizeof(std::uint16_t);
    if (bytes < minBytes) {
        bytes = minBytes;
    }
    HGLOBAL block = ::GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (block == nullptr) {
        return nullptr;
    }
    void* p = ::GlobalLock(block);
    if (p != nullptr && !units.empty()) {
        std::memcpy(p, units.data(), units.size() * sizeof(std::uint16_t));
    }
    ::GlobalUnlock(block);
    return block;
}

/// The registered clipboard format browsers use for a dragged link (UTF-16, one URL).
CLIPFORMAT UrlWFormat() {
    static const CLIPFORMAT format = static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(L"UniformResourceLocatorW"));
    return format;
}

/// A data object another process might hand over. GetData hands out `Block` (owned by this object) with
/// `Releaser` as pUnkForRelease, so ReleaseStgMedium never frees it and the test can count releases.
/// QueryGetData answers yes for CF_HDROP while OffersFiles, for UniformResourceLocatorW while OffersUrlW and for
/// CF_UNICODETEXT while OffersUnicodeText; GetData serves the block of each offered format (Block, UrlBlock, TextBlock)
/// and fails for a format the object does not offer, as a real source does.
class FakeDataObject final : public IDataObject {
  public:
    bool OffersFiles = true;
    bool OffersUrlW = false;
    bool OffersUnicodeText = false;
    bool FailGetData = false;
    DWORD Tymed = TYMED_HGLOBAL;
    bool NullHandle = false;
    HGLOBAL Block = nullptr;     // served for CF_HDROP while OffersFiles
    HGLOBAL UrlBlock = nullptr;  // served for UniformResourceLocatorW while OffersUrlW
    HGLOBAL TextBlock = nullptr; // served for CF_UNICODETEXT while OffersUnicodeText
    int GetDataCalls = 0;
    CountingReleaser Releaser;

    ~FakeDataObject() {
        for (HGLOBAL block : {Block, UrlBlock, TextBlock}) {
            if (block != nullptr) {
                ::GlobalFree(block);
            }
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (::IsEqualIID(riid, IID_IUnknown) || ::IsEqualIID(riid, IID_IDataObject)) {
            *object = static_cast<IDataObject*>(this);
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
        ++GetDataCalls;
        if (FailGetData || format == nullptr || medium == nullptr) {
            return DV_E_FORMATETC;
        }
        HGLOBAL served = nullptr;
        if (OffersFiles && format->cfFormat == CF_HDROP) {
            served = Block;
        } else if (OffersUrlW && format->cfFormat == UrlWFormat()) {
            served = UrlBlock;
        } else if (OffersUnicodeText && format->cfFormat == CF_UNICODETEXT) {
            served = TextBlock;
        } else {
            return DV_E_FORMATETC; // a source answers GetData only for what its QueryGetData says it offers
        }
        std::memset(medium, 0, sizeof(*medium));
        medium->tymed = Tymed;
        medium->hGlobal = NullHandle ? nullptr : served;
        medium->pUnkForRelease = &Releaser;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        if (format == nullptr) {
            return E_INVALIDARG;
        }
        if ((format->tymed & TYMED_HGLOBAL) == 0) {
            return DV_E_FORMATETC;
        }
        const bool offered = (OffersFiles && format->cfFormat == CF_HDROP) ||
                             (OffersUrlW && format->cfFormat == UrlWFormat()) ||
                             (OffersUnicodeText && format->cfFormat == CF_UNICODETEXT);
        return offered ? S_OK : DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out != nullptr) {
            out->ptd = nullptr;
        }
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
};

/// A target someone else registered first.
class OtherTarget final : public IDropTarget {
  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (::IsEqualIID(riid, IID_IUnknown) || ::IsEqualIID(riid, IID_IDropTarget)) {
            *object = static_cast<IDropTarget*>(this);
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject*, DWORD, POINTL, DWORD* e) override {
        *e = DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* e) override {
        *e = DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject*, DWORD, POINTL, DWORD* e) override {
        *e = DROPEFFECT_NONE;
        return S_OK;
    }
};

bool NotElevated() { return false; }
bool Elevated() { return true; }

/// Install on a hidden window, run `body` with the registered target, then remove.
void WithInstalledTarget(const std::function<void(HiddenWindow&, IDropTarget*, SinkLog&)>& body) {
    RunOnFreshThread([&body]() {
        smatchet::SetFileDropElevationCheckForTests(&NotElevated);
        HiddenWindow window;
        CHECK(window.Hwnd != nullptr);
        SinkLog log;
        const bool installed = window.Hwnd != nullptr && smatchet::InstallFileDropTarget(window.Hwnd, log.Sink());
        CHECK(installed);
        IDropTarget* target =
            installed ? static_cast<IDropTarget*>(smatchet::FileDropTargetForTests(window.Hwnd)) : nullptr;
        CHECK(target != nullptr);
        if (target != nullptr) {
            body(window, target, log);
        }
        smatchet::RemoveFileDropTarget(window.Hwnd);
        smatchet::SetFileDropElevationCheckForTests(nullptr);
    });
}

} // namespace

TEST_SUITE("Win32FileDropTarget") {

    TEST_CASE("Hover answers copy for a file list offered for copy, and never reads the data") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject data;
            data.Block = MakeHdrop({L"C:\\x\\a.png"});
            const POINTL pt = window.ScreenPoint(30, 40);

            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
            CHECK(target->DragEnter(&data, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            CHECK(log.Overs == 1);
            CHECK(log.LastX == doctest::Approx(30.0f));
            CHECK(log.LastY == doctest::Approx(40.0f));

            effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            CHECK(target->DragOver(0, window.ScreenPoint(50, 60), &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            CHECK(log.Overs == 2);
            CHECK(log.LastX == doctest::Approx(50.0f));

            CHECK(target->DragLeave() == S_OK);
            CHECK(log.Leaves == 1);
            CHECK(data.GetDataCalls == 0);
            CHECK(log.Drops == 0);
        });
    }

    TEST_CASE("Hover answers none for text, a link-only or a move-only source") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            FakeDataObject text;
            text.OffersFiles = false;
            DWORD effect = DROPEFFECT_COPY;
            target->DragEnter(&text, 0, pt, &effect);
            CHECK(effect == DROPEFFECT_NONE);
            effect = DROPEFFECT_COPY;
            target->DragOver(0, pt, &effect);
            CHECK(effect == DROPEFFECT_NONE);
            target->DragLeave();

            FakeDataObject files;
            files.Block = MakeHdrop({L"C:\\x\\a.png"});
            effect = DROPEFFECT_LINK;
            target->DragEnter(&files, 0, pt, &effect);
            CHECK(effect == DROPEFFECT_NONE);
            target->DragLeave();
            effect = DROPEFFECT_MOVE; // the Recycle Bin offers only a move
            target->DragEnter(&files, 0, pt, &effect);
            CHECK(effect == DROPEFFECT_NONE);
            target->DragLeave();

            CHECK(log.Overs == 0);
            CHECK(text.GetDataCalls + files.GetDataCalls == 0);
        });
    }

    TEST_CASE("Drop reads once, releases the medium, reports client coordinates and ends the hover") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject data;
            data.Block = MakeHdrop({L"C:\\x\\a.png", L"C:\\x\\\x00e9t\x00e9.log"});
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            target->DragEnter(&data, 0, window.ScreenPoint(5, 5), &effect);
            effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            CHECK(target->Drop(&data, 0, window.ScreenPoint(70, 80), &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            CHECK(data.GetDataCalls == 1);
            CHECK(data.Releaser.Releases == 1);
            CHECK(log.Drops == 1);
            CHECK(log.LastPaths.size() == 2u);
            if (log.LastPaths.size() == 2u) {
                CHECK(log.LastPaths[0] == "C:\\x\\a.png");
                CHECK(log.LastPaths[1] == "C:\\x\\\xc3\xa9t\xc3\xa9.log");
            }
            CHECK(log.LastX == doctest::Approx(70.0f));
            CHECK(log.LastY == doctest::Approx(80.0f));
            CHECK(log.Leaves == 1);
        });
    }

    TEST_CASE("Drop takes nothing from a bad medium, and still releases it and ends the hover") {
        struct Variant {
            const char* Name;
            bool FailGetData;
            DWORD Tymed;
            bool NullHandle;
            bool Terminated;
            bool Empty;
            int ExpectedReleases;
        };
        const Variant variants[] = {
            {"GetData fails", true, TYMED_HGLOBAL, false, true, false, 0},
            {"wrong tymed", false, TYMED_GDI, false, true, false, 1},
            {"null handle", false, TYMED_HGLOBAL, true, true, false, 1},
            {"no double NUL", false, TYMED_HGLOBAL, false, false, false, 1},
            {"empty list", false, TYMED_HGLOBAL, false, true, true, 1},
        };
        for (const Variant& v : variants) {
            WithInstalledTarget([&v](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
                CAPTURE(v.Name); // doctest captures per thread, and the checks run on the target's thread
                FakeDataObject data;
                data.FailGetData = v.FailGetData;
                data.Tymed = v.Tymed;
                data.NullHandle = v.NullHandle;
                data.Block = v.Empty ? MakeHdrop({}) : MakeHdrop({L"C:\\x\\a.png"}, v.Terminated);
                DWORD effect = DROPEFFECT_COPY;
                CHECK(target->Drop(&data, 0, window.ScreenPoint(1, 1), &effect) == S_OK);
                CHECK(effect == DROPEFFECT_NONE);
                CHECK(data.GetDataCalls == 1);
                CHECK(data.Releaser.Releases == v.ExpectedReleases);
                CHECK(log.Drops == 0);
                CHECK(log.Leaves == 1);
            });
        }
    }

    TEST_CASE("Drop skips an entry that does not convert to UTF-8 and keeps the rest") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject data;
            std::wstring loneSurrogate = L"C:\\x\\bad";
            loneSurrogate.push_back(static_cast<wchar_t>(0xD800));
            data.Block = MakeHdrop({loneSurrogate, L"C:\\x\\good.txt"});
            DWORD effect = DROPEFFECT_COPY;
            target->Drop(&data, 0, window.ScreenPoint(1, 1), &effect);
            CHECK(log.Drops == 1);
            CHECK(log.LastPaths.size() == 1u);
            if (log.LastPaths.size() == 1u) {
                CHECK(log.LastPaths[0] == "C:\\x\\good.txt");
            }
        });
    }

    TEST_CASE("A drop from a source that offers no copy is not taken") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject data;
            data.Block = MakeHdrop({L"C:\\x\\a.png"});
            DWORD effect = DROPEFFECT_MOVE;
            target->Drop(&data, 0, window.ScreenPoint(1, 1), &effect);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(data.GetDataCalls == 0);
            CHECK(log.Drops == 0);
            CHECK(log.Leaves == 1);
        });
    }

    TEST_CASE("A call from another thread is ignored") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject data;
            data.Block = MakeHdrop({L"C:\\x\\a.png"});
            const POINTL pt = window.ScreenPoint(1, 1);
            RunOnFreshThread([&]() {
                DWORD effect = DROPEFFECT_COPY;
                target->DragEnter(&data, 0, pt, &effect);
                CHECK(effect == DROPEFFECT_NONE);
                effect = DROPEFFECT_COPY;
                target->Drop(&data, 0, pt, &effect);
                CHECK(effect == DROPEFFECT_NONE);
                target->DragLeave();
            });
            CHECK(data.GetDataCalls == 0);
            CHECK(log.Overs + log.Drops + log.Leaves == 0);
        });
    }

    TEST_CASE("WM_DROPFILES is off while installed and back after removal; remove then install works") {
        RunOnFreshThread([]() {
            smatchet::SetFileDropElevationCheckForTests(&NotElevated);
            HiddenWindow window;
            CHECK(window.Hwnd != nullptr);
            CHECK(window.AcceptsFiles());
            SinkLog log;
            CHECK(smatchet::InstallFileDropTarget(window.Hwnd, log.Sink()));
            CHECK(smatchet::FileDropTargetActive());
            CHECK_FALSE(window.AcceptsFiles());
            CHECK_FALSE(smatchet::InstallFileDropTarget(window.Hwnd, log.Sink())); // already installed

            smatchet::RemoveFileDropTarget(window.Hwnd);
            CHECK_FALSE(smatchet::FileDropTargetActive());
            CHECK(window.AcceptsFiles());
            CHECK(smatchet::FileDropTargetForTests(window.Hwnd) == nullptr);
            smatchet::RemoveFileDropTarget(window.Hwnd); // idempotent

            CHECK(smatchet::InstallFileDropTarget(window.Hwnd, log.Sink()));
            CHECK_FALSE(window.AcceptsFiles());
            smatchet::RemoveFileDropTarget(window.Hwnd);
            CHECK(window.AcceptsFiles());
            smatchet::SetFileDropElevationCheckForTests(nullptr);
        });
    }

    TEST_CASE("A window that already has a drop target is left alone") {
        RunOnFreshThread([]() {
            smatchet::SetFileDropElevationCheckForTests(&NotElevated);
            CHECK(SUCCEEDED(::OleInitialize(nullptr)));
            HiddenWindow window;
            CHECK(window.Hwnd != nullptr);
            OtherTarget other;
            CHECK(::RegisterDragDrop(window.Hwnd, &other) == S_OK);
            SinkLog log;
            CHECK_FALSE(smatchet::InstallFileDropTarget(window.Hwnd, log.Sink())); // DRAGDROP_E_ALREADYREGISTERED
            CHECK_FALSE(smatchet::FileDropTargetActive());
            CHECK(window.AcceptsFiles());
            CHECK(::RevokeDragDrop(window.Hwnd) == S_OK); // the other registration is intact
            ::OleUninitialize();
            smatchet::SetFileDropElevationCheckForTests(nullptr);
        });
    }

    TEST_CASE("Nothing is installed in a multithreaded apartment or an elevated process") {
        RunOnFreshThread([]() {
            smatchet::SetFileDropElevationCheckForTests(&NotElevated);
            CHECK(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
            HiddenWindow window;
            CHECK(window.Hwnd != nullptr);
            SinkLog log;
            CHECK_FALSE(smatchet::InstallFileDropTarget(window.Hwnd, log.Sink()));
            CHECK_FALSE(smatchet::FileDropTargetActive());
            CHECK(window.AcceptsFiles());
            ::CoUninitialize();
            smatchet::SetFileDropElevationCheckForTests(nullptr);
        });
        RunOnFreshThread([]() {
            smatchet::SetFileDropElevationCheckForTests(&Elevated);
            HiddenWindow window;
            CHECK(window.Hwnd != nullptr);
            SinkLog log;
            CHECK_FALSE(smatchet::InstallFileDropTarget(window.Hwnd, log.Sink()));
            CHECK_FALSE(smatchet::FileDropTargetActive());
            CHECK(window.AcceptsFiles());
            smatchet::SetFileDropElevationCheckForTests(nullptr);
        });
    }

    // ---- Text drops (work item 03-windows-link-drag). A data object that offers UniformResourceLocatorW or
    // CF_UNICODETEXT and no file list is a text drop: it answers copy (else link), reads nothing while hovering, takes
    // the text with one GetData at the drop and calls only the sink's Text member, never the file seam.

    TEST_CASE("A text drag with no Text sink is refused and makes no file-seam call (the S0 case, now deliberate)") {
        RunOnFreshThread([]() {
            smatchet::SetFileDropElevationCheckForTests(&NotElevated);
            HiddenWindow window;
            CHECK(window.Hwnd != nullptr);
            SinkLog log;
            log.WithText = false;
            REQUIRE(smatchet::InstallFileDropTarget(window.Hwnd, log.Sink()));
            IDropTarget* target = static_cast<IDropTarget*>(smatchet::FileDropTargetForTests(window.Hwnd));
            REQUIRE(target != nullptr);
            const POINTL pt = window.ScreenPoint(10, 10);
            FakeDataObject text;
            text.OffersFiles = false;
            text.OffersUnicodeText = true;
            text.TextBlock = MakeUtf16Block(Utf16(L"BLOOP-1"));
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->DragEnter(&text, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->DragOver(0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(target->DragLeave() == S_OK);
            effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->Drop(&text, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(text.GetDataCalls == 0);
            CHECK(log.Overs == 0);
            CHECK(log.Leaves == 0);
            CHECK(log.Drops == 0);
            CHECK(log.Texts.empty());
            smatchet::RemoveFileDropTarget(window.Hwnd);
            smatchet::SetFileDropElevationCheckForTests(nullptr);
        });
    }

    TEST_CASE("Text hover answers copy, else link, never move, reads nothing and calls no file seam") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            FakeDataObject link;
            link.OffersFiles = false;
            link.OffersUrlW = true;
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
            CHECK(target->DragEnter(&link, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            effect = DROPEFFECT_LINK | DROPEFFECT_MOVE;
            CHECK(target->DragOver(0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_LINK);
            effect = DROPEFFECT_MOVE;
            CHECK(target->DragOver(0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(target->DragLeave() == S_OK);
            CHECK(link.GetDataCalls == 0);
            CHECK(log.Overs == 0);
            CHECK(log.Leaves == 0);
            CHECK(log.Drops == 0);
            CHECK(log.Texts.empty());
        });
    }

    TEST_CASE("Text hover and drop are refused while the host blocks text, and nothing is read") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            log.TextIsBlocked = true;
            FakeDataObject link;
            link.OffersFiles = false;
            link.OffersUrlW = true;
            link.UrlBlock = MakeUtf16Block(Utf16(L"https://x.atlassian.net/browse/A-1"));
            DWORD effect = DROPEFFECT_COPY;
            CHECK(target->DragEnter(&link, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            effect = DROPEFFECT_COPY;
            CHECK(target->DragOver(0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            effect = DROPEFFECT_COPY;
            CHECK(target->Drop(&link, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(link.GetDataCalls == 0);
            CHECK(log.Texts.empty());
            CHECK(log.Leaves == 0);
            // The flag is read at every call: once it clears, the same kind of drag is taken.
            log.TextIsBlocked = false;
            effect = DROPEFFECT_COPY;
            CHECK(target->DragEnter(&link, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            target->DragLeave();
        });
    }

    TEST_CASE(
        "A text drop prefers the URL form, takes it with one GetData, releases the medium and posts the exact text") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            FakeDataObject link;
            link.OffersFiles = false;
            link.OffersUrlW = true;
            link.OffersUnicodeText = true;
            link.UrlBlock = MakeUtf16Block(Utf16(L"https://x.atlassian.net/browse/BLOOP-1"));
            link.TextBlock = MakeUtf16Block(Utf16(L"the page title"));
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
            CHECK(target->DragEnter(&link, 0, pt, &effect) == S_OK);
            CHECK(link.GetDataCalls == 0);
            effect = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
            CHECK(target->Drop(&link, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            CHECK(link.GetDataCalls == 1);
            CHECK(link.Releaser.Releases == 1);
            REQUIRE(log.Texts.size() == 1);
            CHECK(log.Texts[0] == "https://x.atlassian.net/browse/BLOOP-1");
            CHECK_FALSE(log.LastTruncated);
            CHECK(log.Drops == 0);
            CHECK(log.Overs == 0);
            CHECK(log.Leaves == 0);
        });
    }

    TEST_CASE("A text drop of Unicode text only, from a source that allows only link, answers link") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject text;
            text.OffersFiles = false;
            text.OffersUnicodeText = true;
            text.TextBlock = MakeUtf16Block(Utf16(L"see BLOOP-109 and \x00e9"));
            DWORD effect = DROPEFFECT_LINK | DROPEFFECT_MOVE;
            CHECK(target->Drop(&text, 0, window.ScreenPoint(10, 10), &effect) == S_OK);
            CHECK(effect == DROPEFFECT_LINK);
            REQUIRE(log.Texts.size() == 1);
            CHECK(log.Texts[0] == "see BLOOP-109 and \xC3\xA9");
            CHECK(text.GetDataCalls == 1);
            CHECK(text.Releaser.Releases == 1);
        });
    }

    TEST_CASE("A source that allows only move gets none for text and nothing is read") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject text;
            text.OffersFiles = false;
            text.OffersUnicodeText = true;
            text.TextBlock = MakeUtf16Block(Utf16(L"BLOOP-1"));
            DWORD effect = DROPEFFECT_MOVE;
            CHECK(target->Drop(&text, 0, window.ScreenPoint(10, 10), &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(text.GetDataCalls == 0);
            CHECK(log.Texts.empty());
        });
    }

    TEST_CASE("An object that offers a file list and text is a file drop") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject both;
            both.OffersUnicodeText = true;
            both.TextBlock = MakeUtf16Block(Utf16(L"BLOOP-1"));
            both.Block = MakeHdrop({L"C:\\x\\a.md"});
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->Drop(&both, 0, window.ScreenPoint(10, 10), &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            CHECK(log.Drops == 1);
            CHECK(log.Texts.empty());
            CHECK(log.Leaves == 1);
        });
    }

    TEST_CASE("A text drop takes nothing from a bad medium, and still releases it") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            struct Variant {
                const char* Name;
                std::function<void(FakeDataObject&)> Setup;
                int ExpectedReleases;
            };
            const Variant variants[] = {
                {"a non-global medium", [](FakeDataObject& o) { o.Tymed = TYMED_GDI; }, 1},
                {"a null handle", [](FakeDataObject& o) { o.NullHandle = true; }, 1},
                {"a failed GetData", [](FakeDataObject& o) { o.FailGetData = true; }, 0},
                {"a lone high surrogate",
                 [](FakeDataObject& o) {
                     ::GlobalFree(o.TextBlock);
                     o.TextBlock = MakeUtf16Block({0xD83Du, static_cast<std::uint16_t>('a')});
                 },
                 1},
                {"a zero-size block",
                 [](FakeDataObject& o) {
                     ::GlobalFree(o.TextBlock);
                     o.TextBlock = ::GlobalAlloc(GMEM_MOVEABLE, 0);
                 },
                 1},
                {"a block with no text",
                 [](FakeDataObject& o) {
                     ::GlobalFree(o.TextBlock);
                     o.TextBlock = MakeUtf16Block({0u, static_cast<std::uint16_t>('a')});
                 },
                 1},
            };
            for (const Variant& variant : variants) {
                CAPTURE(variant.Name);
                FakeDataObject text;
                text.OffersFiles = false;
                text.OffersUnicodeText = true;
                text.TextBlock = MakeUtf16Block(Utf16(L"BLOOP-1"));
                variant.Setup(text);
                DWORD effect = DROPEFFECT_COPY;
                CHECK(target->Drop(&text, 0, pt, &effect) == S_OK);
                CHECK(effect == DROPEFFECT_NONE);
                CHECK(text.GetDataCalls == 1);
                CHECK(text.Releaser.Releases == variant.ExpectedReleases);
            }
            CHECK(log.Texts.empty());
        });
    }

    TEST_CASE("A text block larger than the read cap posts its first 64 KiB, truncated, even when a surrogate pair "
              "straddles the cap") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            {
                FakeDataObject big;
                big.OffersFiles = false;
                big.OffersUnicodeText = true;
                big.TextBlock =
                    MakeUtf16Block(std::vector<std::uint16_t>(70000u, static_cast<std::uint16_t>('a')), false);
                DWORD effect = DROPEFFECT_COPY;
                CHECK(target->Drop(&big, 0, pt, &effect) == S_OK);
                CHECK(effect == DROPEFFECT_COPY);
                REQUIRE(log.Texts.size() == 1);
                CHECK(log.Texts[0].size() == 65536u);
                CHECK(log.LastTruncated);
            }
            {
                // 65,535 letters, then a surrogate pair whose high half is the last unit the cap reads.
                std::vector<std::uint16_t> units(65535u, static_cast<std::uint16_t>('a'));
                units.push_back(0xD83Du);
                units.push_back(0xDE00u);
                FakeDataObject pair;
                pair.OffersFiles = false;
                pair.OffersUnicodeText = true;
                pair.TextBlock = MakeUtf16Block(units, false);
                DWORD effect = DROPEFFECT_COPY;
                CHECK(target->Drop(&pair, 0, pt, &effect) == S_OK);
                CHECK(effect == DROPEFFECT_COPY);
                REQUIRE(log.Texts.size() == 2);
                CHECK(log.Texts[1].size() == 65535u);
                CHECK(log.LastTruncated);
            }
        });
    }

    TEST_CASE("A NUL-terminated URL inside an oversized block posts exactly that URL and is not truncated") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject link;
            link.OffersFiles = false;
            link.OffersUrlW = true;
            link.UrlBlock = MakeUtf16Block(Utf16(L"https://x.atlassian.net/browse/BLOOP-7"), true, 200000u);
            DWORD effect = DROPEFFECT_COPY;
            CHECK(target->Drop(&link, 0, window.ScreenPoint(10, 10), &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            REQUIRE(log.Texts.size() == 1);
            CHECK(log.Texts[0] == "https://x.atlassian.net/browse/BLOOP-7");
            CHECK_FALSE(log.LastTruncated);
        });
    }

    TEST_CASE("An object that offers none of the three formats reads nothing at hover or drop") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            FakeDataObject other; // as if it offered only CF_TEXT or HTML Format, which are never read
            other.OffersFiles = false;
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->DragEnter(&other, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->Drop(&other, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(other.GetDataCalls == 0);
            CHECK(log.Drops == 0);
            CHECK(log.Texts.empty());
            CHECK(log.Leaves == 2); // the file seam is told at the enter and at the end of the drop, as before
        });
    }

    TEST_CASE("A drop with no preceding enter is classified at the drop") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject link;
            link.OffersFiles = false;
            link.OffersUrlW = true;
            link.UrlBlock = MakeUtf16Block(Utf16(L"BLOOP-1"));
            DWORD effect = DROPEFFECT_COPY;
            CHECK(target->Drop(&link, 0, window.ScreenPoint(10, 10), &effect) == S_OK);
            CHECK(effect == DROPEFFECT_COPY);
            REQUIRE(log.Texts.size() == 1);
            CHECK(log.Texts[0] == "BLOOP-1");
        });
    }

    TEST_CASE("A hover posted for files is still ended when the drop turns out to be text") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            FakeDataObject shifty;
            shifty.Block = MakeHdrop({L"C:\\x\\a.md"});
            DWORD effect = DROPEFFECT_COPY;
            CHECK(target->DragEnter(&shifty, 0, pt, &effect) == S_OK);
            CHECK(log.Overs == 1);
            // The source stops offering a file list and offers text instead.
            shifty.OffersFiles = false;
            shifty.OffersUnicodeText = true;
            shifty.TextBlock = MakeUtf16Block(Utf16(L"BLOOP-1"));
            effect = DROPEFFECT_COPY;
            CHECK(target->Drop(&shifty, 0, pt, &effect) == S_OK);
            REQUIRE(log.Texts.size() == 1);
            CHECK(log.Drops == 0);
            CHECK(log.Leaves == 1);
        });
    }

    TEST_CASE("A text drop from another thread is ignored") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject link;
            link.OffersFiles = false;
            link.OffersUrlW = true;
            link.UrlBlock = MakeUtf16Block(Utf16(L"BLOOP-1"));
            const POINTL pt = window.ScreenPoint(10, 10);
            DWORD effect = DROPEFFECT_COPY;
            HRESULT enter = E_FAIL;
            HRESULT drop = E_FAIL;
            DWORD dropAnswer = DROPEFFECT_COPY;
            std::thread other([&]() {
                enter = target->DragEnter(&link, 0, pt, &effect);
                DWORD dropEffect = DROPEFFECT_COPY;
                drop = target->Drop(&link, 0, pt, &dropEffect);
                dropAnswer = dropEffect;
            });
            other.join();
            CHECK(enter == S_OK);
            CHECK(drop == S_OK);
            CHECK(dropAnswer == DROPEFFECT_NONE);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(link.GetDataCalls == 0);
            CHECK(log.Texts.empty());
        });
    }

} // TEST_SUITE

#endif // _WIN32
