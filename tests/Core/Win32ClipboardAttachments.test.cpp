// Windows unit lane for the real clipboard attachment source (plan
// input-ux-w3-attachments-drop-paste, slice S4): one serialized case writes
// CF_DIB, CF_HDROP and text with SetClipboardData and reads each back through
// MakePlatformClipboardAttachmentSource(). Elsewhere the file is empty; the stub
// branch is covered by compiling Win32ClipboardAttachments.cpp on Linux.
//
// The case borrows the session clipboard and puts the previous text back at the
// end. If the clipboard cannot be opened for writing (a CI session without one),
// it warns and stops instead of failing.

#if defined(_WIN32)

#include "ClipboardAttachmentSource.h"

#include <doctest/doctest.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using smatchet::ClipboardReadLimits;
using smatchet::ClipboardReadResult;

struct ClipboardItem {
    UINT Format;
    std::vector<unsigned char> Bytes;
};

bool OpenWithRetry(HWND owner) {
    for (int i = 0; i < 50; ++i) {
        if (OpenClipboard(owner) != FALSE) {
            return true;
        }
        Sleep(20);
    }
    return false;
}

bool SetClipboardItems(HWND owner, const std::vector<ClipboardItem>& items) {
    if (!OpenWithRetry(owner)) {
        return false;
    }
    bool ok = EmptyClipboard() != FALSE;
    for (const ClipboardItem& item : items) {
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, item.Bytes.size());
        if (h == nullptr) {
            ok = false;
            break;
        }
        void* p = GlobalLock(h);
        std::memcpy(p, item.Bytes.data(), item.Bytes.size());
        GlobalUnlock(h);
        if (SetClipboardData(item.Format, h) == nullptr) {
            GlobalFree(h);
            ok = false;
        }
    }
    CloseClipboard();
    return ok;
}

std::wstring SaveText() {
    std::wstring saved;
    if (!OpenWithRetry(nullptr)) {
        return saved;
    }
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h != nullptr) {
        const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h));
        if (p != nullptr) {
            saved.assign(p, wcsnlen(p, GlobalSize(h) / sizeof(wchar_t)));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return saved;
}

std::vector<unsigned char> TextItem(const std::wstring& text) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(text.c_str());
    return std::vector<unsigned char>(p, p + (text.size() + 1u) * sizeof(wchar_t));
}

// A 2x2 bottom-up 32-bit BI_RGB DIB.
std::vector<unsigned char> SmallDib() {
    std::vector<unsigned char> b(sizeof(BITMAPINFOHEADER) + 16u, 0u);
    BITMAPINFOHEADER header = {};
    header.biSize = sizeof(BITMAPINFOHEADER);
    header.biWidth = 2;
    header.biHeight = 2;
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    std::memcpy(b.data(), &header, sizeof(header));
    for (std::size_t i = sizeof(BITMAPINFOHEADER); i < b.size(); ++i) {
        b[i] = static_cast<unsigned char>(i * 7u);
    }
    return b;
}

// A wide DROPFILES block: a 20-byte header (pFiles = 20, fWide = 1), then the
// double-NUL-terminated list. Built by hand to keep <shlobj.h> out of the test.
std::vector<unsigned char> DropList(const std::vector<std::wstring>& paths) {
    std::vector<unsigned char> b(20u, 0u);
    b[0] = 20u;
    b[16] = 1u;
    for (const std::wstring& path : paths) {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(path.c_str());
        b.insert(b.end(), p, p + (path.size() + 1u) * sizeof(wchar_t));
    }
    b.push_back(0);
    b.push_back(0);
    return b;
}

ClipboardReadLimits DefaultLimits() {
    ClipboardReadLimits limits;
    limits.MaxFiles = 20;
    limits.MaxImageBytes = 100ull * 1024u * 1024u;
    limits.MaxImageSide = 16384;
    limits.MaxImagePixels = 64ull * 1000u * 1000u;
    return limits;
}

// Copies one format's raw block off the clipboard (retrying a busy clipboard).
bool ReadRawFormat(UINT format, std::vector<unsigned char>& out) {
    out.clear();
    if (!OpenWithRetry(nullptr)) {
        return false;
    }
    HANDLE h = GetClipboardData(format);
    if (h != nullptr) {
        const unsigned char* p = static_cast<const unsigned char*>(GlobalLock(h));
        if (p != nullptr) {
            out.assign(p, p + GlobalSize(h));
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return !out.empty();
}

bool DecodeDib(const std::vector<unsigned char>& block, std::vector<unsigned char>& outRgba) {
    smatchet::clipboard::ClipboardImageLimits limits;
    limits.MaxPixels = 100;
    const smatchet::clipboard::DibInfo info = smatchet::clipboard::ParseDibHeader(block.data(), block.size(), limits);
    return info.Ok && smatchet::clipboard::DibToRgba(block.data(), block.size(), info, outRgba);
}

const char* const kBusy = "The clipboard is in use by another application. Try again.";

// Clipboard listeners (Win+V history, WSLg's msrdc) open the clipboard on every
// change, so a read that finds it busy is retried for up to ~2 s.
ClipboardReadResult ReadSettled(smatchet::IClipboardAttachmentSource& source, const ClipboardReadLimits& limits) {
    ClipboardReadResult result = source.Read(limits);
    for (int i = 0; i < 6 && result.K == ClipboardReadResult::Kind::Error && result.Error == kBusy; ++i) {
        Sleep(300);
        result = source.Read(limits);
    }
    return result;
}

// Puts the saved text back and destroys the owner window on every exit, a
// failed REQUIRE included. Only CF_UNICODETEXT is saved: an image or a file
// list the developer had copied is not restored.
class ClipboardTestScope {
  public:
    ClipboardTestScope(HWND owner, std::wstring savedText) : owner_(owner), savedText_(std::move(savedText)) {}
    ~ClipboardTestScope() {
        if (restore_) {
            SetClipboardItems(owner_, {{CF_UNICODETEXT, TextItem(savedText_)}});
        }
        DestroyWindow(owner_);
    }
    ClipboardTestScope(const ClipboardTestScope&) = delete;
    ClipboardTestScope& operator=(const ClipboardTestScope&) = delete;
    void ArmRestore() { restore_ = true; }

  private:
    HWND owner_;
    std::wstring savedText_;
    bool restore_ = false;
};

} // namespace

// Overwrites the session clipboard (its text is put back at the end).
TEST_CASE("Win32 clipboard attachment source reads back what SetClipboardData wrote") {
    HWND owner = CreateWindowExW(0, L"STATIC", L"smatchet-clipboard-test", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                 nullptr, nullptr);
    REQUIRE(owner != nullptr);
    ClipboardTestScope scope(owner, SaveText());
    std::unique_ptr<smatchet::IClipboardAttachmentSource> source = smatchet::MakePlatformClipboardAttachmentSource();
    REQUIRE(source != nullptr);

    scope.ArmRestore(); // even a half-failed write below may have emptied the clipboard
    if (!SetClipboardItems(owner, {{CF_DIB, SmallDib()}})) {
        WARN_MESSAGE(false, "clipboard not writable in this session; Win32 clipboard case skipped");
        return;
    }
    smatchet::ClipboardAttachmentProbe probe = source->Probe();
    CHECK(probe.HasImage);
    CHECK_FALSE(probe.HasText);
    CHECK_FALSE(probe.HasFiles);
    // Written as CF_DIB; the system synthesizes CF_DIBV5 from it, which is the format the source reads first.
    ClipboardReadResult image = ReadSettled(*source, DefaultLimits());
    if (image.K == ClipboardReadResult::Kind::Error && image.Error == kBusy) {
        WARN_MESSAGE(false, "clipboard held by another process; Win32 clipboard case skipped");
        return;
    }
    REQUIRE(image.K == ClipboardReadResult::Kind::Image);
    smatchet::clipboard::ClipboardImageLimits imageLimits;
    imageLimits.MaxPixels = 100;
    const smatchet::clipboard::PngCheck png =
        smatchet::clipboard::CheckPngBlob(image.PngBytes, imageLimits, image.PngBytes.size());
    CHECK(png.Ok);
    CHECK(png.Width == 2u);
    CHECK(png.Height == 2u);

    // The block Read() converted is the system's synthesized CF_DIBV5: its pixels must be exactly the
    // CF_DIB pixels that were written (a wrong pixel offset would shift the image without any error).
    const std::vector<unsigned char> written = SmallDib();
    std::vector<unsigned char> v5Block;
    REQUIRE(ReadRawFormat(CF_DIBV5, v5Block));
    std::vector<unsigned char> writtenRgba;
    std::vector<unsigned char> v5Rgba;
    REQUIRE(DecodeDib(written, writtenRgba));
    REQUIRE(DecodeDib(v5Block, v5Rgba));
    CHECK(v5Rgba == writtenRgba);

    // An explicit CF_DIBV5 the parser refuses (16-bit) falls back to a valid CF_DIB.
    std::vector<unsigned char> badV5 = SmallDib();
    badV5[14] = 16u; // biBitCount
    REQUIRE(SetClipboardItems(owner, {{CF_DIBV5, badV5}, {CF_DIB, SmallDib()}}));
    CHECK(ReadSettled(*source, DefaultLimits()).K == ClipboardReadResult::Kind::Image);
    // Both refused: the CF_DIB reason is reported.
    REQUIRE(SetClipboardItems(owner, {{CF_DIBV5, badV5}, {CF_DIB, badV5}}));
    const ClipboardReadResult bothBad = ReadSettled(*source, DefaultLimits());
    CHECK(bothBad.K == ClipboardReadResult::Kind::Error);
    CHECK(bothBad.Error == "The clipboard image format is not supported.");
    REQUIRE(SetClipboardItems(owner, {{CF_DIB, SmallDib()}}));

    ClipboardReadLimits tight = DefaultLimits();
    tight.MaxImagePixels = 3;
    const ClipboardReadResult tooBig = ReadSettled(*source, tight);
    CHECK(tooBig.K == ClipboardReadResult::Kind::Error);
    CHECK(tooBig.Error == "The clipboard image is too large.");

    REQUIRE(SetClipboardItems(owner, {{CF_HDROP, DropList({L"C:\\clip\\a.png", L"C:\\clip\\\u00e9.log"})}}));
    probe = source->Probe();
    CHECK(probe.HasFiles);
    CHECK_FALSE(probe.HasText);
    ClipboardReadResult files = ReadSettled(*source, DefaultLimits());
    REQUIRE(files.K == ClipboardReadResult::Kind::Files);
    REQUIRE(files.FilePaths.size() == 2u);
    CHECK(files.FilePaths[0] == "C:\\clip\\a.png");
    CHECK(files.FilePaths[1] == "C:\\clip\\\xC3\xA9.log");
    CHECK(files.SkippedFiles == 0u);
    ClipboardReadLimits oneFile = DefaultLimits();
    oneFile.MaxFiles = 1;
    const ClipboardReadResult tooMany = ReadSettled(*source, oneFile);
    CHECK(tooMany.K == ClipboardReadResult::Kind::Error);
    CHECK(tooMany.Error == "Too many files were copied.");

    REQUIRE(SetClipboardItems(owner, {{CF_DIB, SmallDib()}, {CF_UNICODETEXT, TextItem(L"hello")}}));
    probe = source->Probe();
    CHECK(probe.HasText);
    CHECK(ReadSettled(*source, DefaultLimits()).K == ClipboardReadResult::Kind::None);
}

#endif // _WIN32
