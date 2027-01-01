// The options the open-file dialog is given, and the paths taken from it (Win32PickFiles.cpp). No dialog is shown: this
// process registers a stand-in for the system's dialog class, and the test stops before the picker runs if COM would
// not hand out that stand-in.

#include "doctest/doctest.h"

#ifdef _WIN32

#include "Win32PickFiles.h"

#include <cstddef>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>

namespace {

// Lives on the test's stack, so it does not count references.
template <typename Interface> class OnStack : public Interface {
  public:
    STDMETHODIMP QueryInterface(REFIID, void** out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }

  protected:
    OnStack() = default;
    OnStack(const OnStack&) = default;
    OnStack(OnStack&&) = default;
    OnStack& operator=(const OnStack&) = default;
    OnStack& operator=(OnStack&&) = default;
    ~OnStack() = default; // a COM interface has no virtual destructor, so nothing is deleted through this class
};

class FakeItem final : public OnStack<IShellItem> {
  public:
    explicit FakeItem(std::wstring path) : path_(std::move(path)) {}

    STDMETHODIMP GetDisplayName(SIGDN, LPWSTR* name) override {
        const std::size_t units = path_.size() + 1;
        *name = static_cast<LPWSTR>(CoTaskMemAlloc(units * sizeof(wchar_t))); // the caller frees it
        if (*name == nullptr) {
            return E_OUTOFMEMORY;
        }
        std::wmemcpy(*name, path_.c_str(), units);
        return S_OK;
    }
    STDMETHODIMP BindToHandler(IBindCtx*, REFGUID, REFIID, void**) override { return E_NOTIMPL; }
    STDMETHODIMP GetParent(IShellItem**) override { return E_NOTIMPL; }
    STDMETHODIMP GetAttributes(SFGAOF, SFGAOF*) override { return E_NOTIMPL; }
    STDMETHODIMP Compare(IShellItem*, SICHINTF, int*) override { return E_NOTIMPL; }

  private:
    std::wstring path_;
};

class FakeItems final : public OnStack<IShellItemArray> {
  public:
    std::vector<FakeItem> items;

    STDMETHODIMP GetCount(DWORD* count) override {
        *count = static_cast<DWORD>(items.size());
        return S_OK;
    }
    STDMETHODIMP GetItemAt(DWORD index, IShellItem** item) override {
        *item = index < items.size() ? &items[index] : nullptr;
        return *item != nullptr ? S_OK : E_INVALIDARG;
    }
    STDMETHODIMP BindToHandler(IBindCtx*, REFGUID, REFIID, void**) override { return E_NOTIMPL; }
    STDMETHODIMP GetPropertyStore(GETPROPERTYSTOREFLAGS, REFIID, void**) override { return E_NOTIMPL; }
    STDMETHODIMP GetPropertyDescriptionList(REFPROPERTYKEY, REFIID, void**) override { return E_NOTIMPL; }
    STDMETHODIMP GetAttributes(SIATTRIBFLAGS, SFGAOF, SFGAOF*) override { return E_NOTIMPL; }
    STDMETHODIMP EnumItems(IEnumShellItems**) override { return E_NOTIMPL; }
};

struct Recorded {
    DWORD options = 0;
    int shown = 0;
};

// Lives on the test's stack, so it does not count references.
class FakeDialog final : public IFileOpenDialog {
  public:
    Recorded recorded;
    FakeItems picked; // none: the user cancels

    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (iid == IID_IUnknown || iid == __uuidof(IModalWindow) || iid == __uuidof(IFileDialog) ||
            iid == __uuidof(IFileOpenDialog)) {
            *out = static_cast<IFileOpenDialog*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }

    STDMETHODIMP Show(HWND) override {
        ++recorded.shown;
        return picked.items.empty() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
    }
    STDMETHODIMP SetOptions(FILEOPENDIALOGOPTIONS options) override {
        recorded.options = options;
        return S_OK;
    }
    STDMETHODIMP GetOptions(FILEOPENDIALOGOPTIONS* options) override {
        *options = recorded.options;
        return S_OK;
    }

    STDMETHODIMP SetFileTypes(UINT, const COMDLG_FILTERSPEC*) override { return E_NOTIMPL; }
    STDMETHODIMP SetFileTypeIndex(UINT) override { return E_NOTIMPL; }
    STDMETHODIMP GetFileTypeIndex(UINT*) override { return E_NOTIMPL; }
    STDMETHODIMP Advise(IFileDialogEvents*, DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP Unadvise(DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP SetDefaultFolder(IShellItem*) override { return E_NOTIMPL; }
    STDMETHODIMP SetFolder(IShellItem*) override { return E_NOTIMPL; }
    STDMETHODIMP GetFolder(IShellItem**) override { return E_NOTIMPL; }
    STDMETHODIMP GetCurrentSelection(IShellItem**) override { return E_NOTIMPL; }
    STDMETHODIMP SetFileName(LPCWSTR) override { return E_NOTIMPL; }
    STDMETHODIMP GetFileName(LPWSTR*) override { return E_NOTIMPL; }
    STDMETHODIMP SetTitle(LPCWSTR) override { return E_NOTIMPL; }
    STDMETHODIMP SetOkButtonLabel(LPCWSTR) override { return E_NOTIMPL; }
    STDMETHODIMP SetFileNameLabel(LPCWSTR) override { return E_NOTIMPL; }
    STDMETHODIMP GetResult(IShellItem**) override { return E_NOTIMPL; }
    STDMETHODIMP AddPlace(IShellItem*, FDAP) override { return E_NOTIMPL; }
    STDMETHODIMP SetDefaultExtension(LPCWSTR) override { return E_NOTIMPL; }
    STDMETHODIMP Close(HRESULT) override { return E_NOTIMPL; }
    STDMETHODIMP SetClientGuid(REFGUID) override { return E_NOTIMPL; }
    STDMETHODIMP ClearClientData() override { return E_NOTIMPL; }
    STDMETHODIMP SetFilter(IShellItemFilter*) override { return E_NOTIMPL; }
    STDMETHODIMP GetResults(IShellItemArray** items) override {
        *items = &picked;
        return S_OK;
    }
    STDMETHODIMP GetSelectedItems(IShellItemArray**) override { return E_NOTIMPL; }
};

class FakeFactory final : public IClassFactory {
  public:
    explicit FakeFactory(FakeDialog& dialog) : dialog_(dialog) {}

    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (iid == IID_IUnknown || iid == IID_IClassFactory) {
            *out = static_cast<IClassFactory*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID iid, void** out) override {
        *out = nullptr;
        return outer != nullptr ? CLASS_E_NOAGGREGATION : dialog_.QueryInterface(iid, out);
    }
    STDMETHODIMP LockServer(BOOL) override { return S_OK; }

  private:
    FakeDialog& dialog_;
};

struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ComScope() = default;
    ~ComScope() {
        if (SUCCEEDED(result)) {
            CoUninitialize();
        }
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
};

struct ClassScope {
    DWORD cookie = 0;
    HRESULT result;
    explicit ClassScope(IClassFactory& factory)
        : result(CoRegisterClassObject(CLSID_FileOpenDialog, &factory, CLSCTX_INPROC_SERVER, REGCLS_MULTIPLEUSE,
                                       &cookie)) {}
    ~ClassScope() {
        if (SUCCEEDED(result)) {
            CoRevokeClassObject(cookie);
        }
    }
    ClassScope(const ClassScope&) = delete;
    ClassScope& operator=(const ClassScope&) = delete;
};

// The stand-in, registered as the system's dialog while this lives.
struct StandInDialog {
    const ComScope com;
    FakeDialog dialog;
    FakeFactory factory{dialog};
    const ClassScope registered{factory};

    StandInDialog() {
        REQUIRE((SUCCEEDED(com.result) || com.result == RPC_E_CHANGED_MODE));
        REQUIRE(SUCCEEDED(registered.result));
        // A real dialog would wait for a click, so make sure first that the picker gets the stand-in.
        IFileOpenDialog* created = nullptr;
        REQUIRE(
            SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&created))));
        const bool standIn = created == static_cast<IFileOpenDialog*>(&dialog);
        created->Release();
        REQUIRE(standIn);
    }
};

} // namespace

TEST_CASE("Win32PickFiles: browsing in the dialog leaves the current directory alone") {
    StandInDialog standIn;
    const FakeDialog& dialog = standIn.dialog;

    bool several = false;
    SUBCASE("one file") {}
    SUBCASE("several files") { several = true; }
    std::vector<std::string> paths;
    CHECK_FALSE(SmatchetWin32PickOpenFilePaths(nullptr, several, "", nullptr, paths));
    CHECK(dialog.recorded.shown == 1);
    CHECK((dialog.recorded.options & FOS_NOCHANGEDIR) != 0);
    CHECK((dialog.recorded.options & FOS_FORCEFILESYSTEM) != 0);
    CHECK(((dialog.recorded.options & FOS_ALLOWMULTISELECT) != 0) == several);
}

TEST_CASE("Win32PickFiles: a picked path comes back in UTF-8; one that UTF-8 cannot carry is left out") {
    StandInDialog standIn;
    const std::wstring halfPair = {L'C', L':', L'\\', static_cast<wchar_t>(0xD83C), L'.', L't', L'x', L't'};
    standIn.dialog.picked.items.emplace_back(halfPair);
    std::vector<std::string> paths;
    std::string folder;
    CHECK_FALSE(SmatchetWin32PickOpenFilePaths(nullptr, true, "", &folder, paths));
    CHECK(paths.empty());
    CHECK(folder.empty());

    standIn.dialog.picked.items.emplace_back(L"C:\\J\x00F6rg\\\x0416.txt");
    REQUIRE(SmatchetWin32PickOpenFilePaths(nullptr, true, "", &folder, paths));
    CHECK(paths == std::vector<std::string>{"C:\\J\xC3\xB6rg\\\xD0\x96.txt"});
    CHECK(folder == "C:/J\xC3\xB6rg");
}

#endif // _WIN32
