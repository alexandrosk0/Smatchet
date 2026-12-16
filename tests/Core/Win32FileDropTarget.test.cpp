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

/// The registered clipboard format browsers use for a dragged link (UTF-16, one URL).
CLIPFORMAT UrlWFormat() {
    static const CLIPFORMAT format = static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(L"UniformResourceLocatorW"));
    return format;
}

/// A data object another process might hand over. GetData hands out `Block` (owned by this object) with
/// `Releaser` as pUnkForRelease, so ReleaseStgMedium never frees it and the test can count releases.
/// QueryGetData answers yes for CF_HDROP while OffersFiles, for UniformResourceLocatorW while OffersUrlW and for
/// CF_UNICODETEXT while OffersUnicodeText; GetData serves only CF_HDROP, and only while OffersFiles (a source that does
/// not offer a format fails GetData for it, as a real one does).
class FakeDataObject final : public IDataObject {
  public:
    bool OffersFiles = true;
    bool OffersUrlW = false;
    bool OffersUnicodeText = false;
    bool FailGetData = false;
    DWORD Tymed = TYMED_HGLOBAL;
    bool NullHandle = false;
    HGLOBAL Block = nullptr;
    int GetDataCalls = 0;
    CountingReleaser Releaser;

    ~FakeDataObject() {
        if (Block != nullptr) {
            ::GlobalFree(Block);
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
        if (FailGetData || format == nullptr || medium == nullptr || format->cfFormat != CF_HDROP || !OffersFiles) {
            return DV_E_FORMATETC;
        }
        std::memset(medium, 0, sizeof(*medium));
        medium->tymed = Tymed;
        medium->hGlobal = NullHandle ? nullptr : Block;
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

    // ---- Characterization (work item 03-windows-link-drag, slice S0): what the target does today for a drag that
    // offers no file list. They pin the behaviour the text-drop slices change on purpose, so the change shows up as a
    // deliberate edit of these cases and not as a surprise.

    TEST_CASE("Characterization: a text-only object answers none and calls Leave at every enter, over and leave") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            const POINTL pt = window.ScreenPoint(10, 10);
            FakeDataObject text;
            text.OffersFiles = false;
            text.OffersUnicodeText = true;
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->DragEnter(&text, 0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->DragOver(0, pt, &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(log.Leaves == 2);
            CHECK(target->DragLeave() == S_OK);
            CHECK(log.Leaves == 3);
            CHECK(log.Overs == 0);
            CHECK(log.Drops == 0);
            CHECK(text.GetDataCalls == 0);
        });
    }

    TEST_CASE("Characterization: a drop whose object offers no file list still asks for CF_HDROP once, then Leaves") {
        WithInstalledTarget([](HiddenWindow& window, IDropTarget* target, SinkLog& log) {
            FakeDataObject text;
            text.OffersFiles = false;
            text.OffersUnicodeText = true;
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_LINK;
            CHECK(target->Drop(&text, 0, window.ScreenPoint(10, 10), &effect) == S_OK);
            CHECK(effect == DROPEFFECT_NONE);
            CHECK(text.GetDataCalls == 1);
            CHECK(text.Releaser.Releases == 0); // the source has no file list, so GetData fails and nothing is released
            CHECK(log.Drops == 0);
            CHECK(log.Leaves == 1);
        });
    }

} // TEST_SUITE

#endif // _WIN32
