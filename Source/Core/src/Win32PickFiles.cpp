#include "Win32PickFiles.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <system_error>
#include <utility>
#include <vector>

#include <ghc/filesystem.hpp>

#include "Logger.h"
#include "Platform/Win32Text.h"

namespace {

bool SetInitialFolder(IFileOpenDialog* dialog, const std::wstring& dirW) {
    if (dirW.empty()) {
        return false;
    }
    std::error_code ec;
    if (!ghc::filesystem::is_directory(ghc::filesystem::path(dirW), ec)) {
        return false;
    }
    IShellItem* folder = nullptr;
    const HRESULT hr = SHCreateItemFromParsingName(dirW.c_str(), nullptr, IID_PPV_ARGS(&folder));
    if (FAILED(hr) || !folder) {
        return false;
    }
    dialog->SetFolder(folder);
    folder->Release();
    return true;
}

} // namespace

bool SmatchetWin32PickOpenFilePaths(void* hwndOwner, bool allowMultiple, const std::string& initialDirUtf8,
                                    std::string* outLastDirectoryUtf8, std::vector<std::string>& outAbsPathsUtf8) {
    outAbsPathsUtf8.clear();
    if (outLastDirectoryUtf8) {
        outLastDirectoryUtf8->clear();
    }

    const HRESULT coinit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // S_FALSE (already initialised on this thread, e.g. by the OLE drop target) also needs its
    // CoUninitialize, or each picker call leaks one COM reference.
    const bool needUninit = SUCCEEDED(coinit);
    if (FAILED(coinit) && coinit != RPC_E_CHANGED_MODE) {
        LOG_WARN("SmatchetWin32PickOpenFilePaths: CoInitializeEx failed hr=0x%08lx",
                 static_cast<unsigned long>(coinit));
        return false;
    }

    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || !dialog) {
        LOG_WARN("SmatchetWin32PickOpenFilePaths: CoCreateInstance(FileOpenDialog) failed hr=0x%08lx",
                 static_cast<unsigned long>(hr));
        if (needUninit) {
            CoUninitialize();
        }
        return false;
    }

    DWORD flags = 0;
    dialog->GetOptions(&flags);
    // FOS_NOCHANGEDIR: browsing must not move the app's current directory into the folder the user looked at.
    flags |= FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
    if (allowMultiple) {
        flags |= FOS_ALLOWMULTISELECT;
    }
    dialog->SetOptions(flags);

    const std::wstring dirW = smatchet::win32::Utf8ToWide(initialDirUtf8);
    SetInitialFolder(dialog, dirW);

    hr = dialog->Show(static_cast<HWND>(hwndOwner));
    if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED) && FAILED(hr)) {
        LOG_WARN("SmatchetWin32PickOpenFilePaths: Show failed hr=0x%08lx", static_cast<unsigned long>(hr));
    }
    if (FAILED(hr)) {
        dialog->Release();
        if (needUninit) {
            CoUninitialize();
        }
        return false;
    }

    IShellItemArray* items = nullptr;
    hr = dialog->GetResults(&items);
    dialog->Release();
    if (FAILED(hr) || !items) {
        if (needUninit) {
            CoUninitialize();
        }
        return false;
    }

    DWORD count = 0;
    items->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        IShellItem* item = nullptr;
        if (FAILED(items->GetItemAt(i, &item)) || !item) {
            continue;
        }
        PWSTR pathW = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pathW)) && pathW) {
            std::string path = smatchet::win32::WideToUtf8(pathW);
            if (path.empty()) {
                LOG_WARN("SmatchetWin32PickOpenFilePaths: skipped a file whose name UTF-8 cannot carry");
            } else {
                outAbsPathsUtf8.push_back(std::move(path));
            }
            CoTaskMemFree(pathW);
        }
        item->Release();
    }
    items->Release();

    if (needUninit) {
        CoUninitialize();
    }

    if (outAbsPathsUtf8.empty()) {
        return false;
    }

    if (outLastDirectoryUtf8) {
        const ghc::filesystem::path p(outAbsPathsUtf8.front());
        if (p.has_parent_path()) {
            *outLastDirectoryUtf8 = p.parent_path().generic_string();
        }
    }
    return true;
}

#else

bool SmatchetWin32PickOpenFilePaths(void*, bool, const std::string&, std::string*,
                                    std::vector<std::string>& outAbsPathsUtf8) {
    outAbsPathsUtf8.clear();
    return false;
}

#endif
