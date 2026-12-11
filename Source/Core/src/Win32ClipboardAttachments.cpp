// The platform clipboard attachment source (plan input-ux-w3-attachments-drop-paste,
// item 21, slice S4). Win32 under _WIN32; a stub elsewhere (Linux, macOS, Android)
// whose Probe() is all false and whose Read() finds nothing.
//
// Read() checks formats in this order. Any text means nothing is attached, since
// the text field pastes it. Then a copied file list, then the registered PNG
// format (checked, never decoded), then a V5 or plain DIB, which the pure helpers
// convert and WIC encodes as PNG.
// Every block is copied out under an RAII clipboard guard and parsed only after
// the clipboard is closed; every size is capped before the copy.

#include "ClipboardAttachmentSource.h"

#include <memory>

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>
#include <wincodec.h>

#include <algorithm>
#include <exception>
#include <new>
#include <limits>
#include <utility>

#include "Logger.h"

namespace smatchet {
namespace {

// OpenClipboard fails while another process (or our own UI thread's text paste)
// holds the clipboard; a short bounded retry covers the usual brief holds.
constexpr int kOpenAttempts = 10;
constexpr DWORD kOpenRetryMs = 30;
// A CF_HDROP block for the per-submit file cap is a few KiB; this bounds the copy.
constexpr std::size_t kMaxDropBlockBytes = 8u * 1024u * 1024u;
// Header, masks and colour table room on top of the pixel rows of a DIB.
constexpr std::size_t kDibHeaderSlackBytes = 64u * 1024u;

ClipboardReadResult ErrorResult(const char* message) {
    ClipboardReadResult result;
    result.K = ClipboardReadResult::Kind::Error;
    result.Error = message;
    return result;
}

UINT PngClipboardFormat() {
    static const UINT format = RegisterClipboardFormatW(L"PNG");
    return format;
}

bool FormatAvailable(UINT format) { return format != 0u && IsClipboardFormatAvailable(format) != FALSE; }

class ClipboardGuard {
  public:
    ClipboardGuard() = default;
    ~ClipboardGuard() { Close(); }
    ClipboardGuard(const ClipboardGuard&) = delete;
    ClipboardGuard& operator=(const ClipboardGuard&) = delete;

    bool Open() {
        for (int attempt = 0; attempt < kOpenAttempts; ++attempt) {
            if (OpenClipboard(nullptr) != FALSE) {
                open_ = true;
                return true;
            }
            Sleep(kOpenRetryMs);
        }
        return false;
    }

    void Close() {
        if (open_) {
            CloseClipboard();
            open_ = false;
        }
    }

  private:
    bool open_ = false;
};

class GlobalLockGuard {
  public:
    explicit GlobalLockGuard(HGLOBAL handle) : handle_(handle), data_(GlobalLock(handle)) {}
    ~GlobalLockGuard() {
        if (data_ != nullptr) {
            GlobalUnlock(handle_);
        }
    }
    GlobalLockGuard(const GlobalLockGuard&) = delete;
    GlobalLockGuard& operator=(const GlobalLockGuard&) = delete;
    const unsigned char* Data() const { return static_cast<const unsigned char*>(data_); }

  private:
    HGLOBAL handle_;
    void* data_;
};

// Balances a successful CoInitializeEx on every exit, an exception included.
class CoInitScope {
  public:
    explicit CoInitScope(bool initialized) : initialized_(initialized) {}
    ~CoInitScope() {
        if (initialized_) {
            CoUninitialize();
        }
    }
    CoInitScope(const CoInitScope&) = delete;
    CoInitScope& operator=(const CoInitScope&) = delete;

  private:
    bool initialized_;
};

template <class T> class ComHolder {
  public:
    ComHolder() = default;
    ~ComHolder() {
        if (ptr_ != nullptr) {
            ptr_->Release();
        }
    }
    ComHolder(const ComHolder&) = delete;
    ComHolder& operator=(const ComHolder&) = delete;
    T** Out() { return &ptr_; }
    T* operator->() const { return ptr_; }
    T* Get() const { return ptr_; }

  private:
    T* ptr_ = nullptr;
};

// Copies one clipboard format's HGLOBAL block out. The clipboard must be open.
// Fails when the format cannot be rendered, the block is empty, or it is larger
// than maxBytes (checked before any byte is copied).
bool CopyClipboardBlock(UINT format, std::size_t maxBytes, std::vector<unsigned char>& out, bool& outTooLarge) {
    out.clear();
    outTooLarge = false;
    /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms typical; 30s when the owner renders on demand and has hung
    HANDLE handle = GetClipboardData(format);
    if (handle == nullptr) {
        return false;
    }
    const SIZE_T size = GlobalSize(handle);
    if (size == 0u) {
        return false;
    }
    if (size > maxBytes) {
        outTooLarge = true;
        return false;
    }
    GlobalLockGuard lock(handle);
    if (lock.Data() == nullptr) {
        return false;
    }
    out.assign(lock.Data(), lock.Data() + size);
    return true;
}

ClipboardReadResult BlockError(bool tooLarge, const char* what) {
    if (tooLarge) {
        return ErrorResult(what);
    }
    return ErrorResult("The clipboard data could not be read.");
}

bool EncodePngWicInitialized(std::vector<unsigned char>& rgba, std::uint32_t width, std::uint32_t height,
                             std::vector<unsigned char>& outPng) {
    // WIC's 32bppBGRA is available on every supported Windows; swap in place.
    for (std::size_t i = 0; i + 3u < rgba.size(); i += 4u) {
        std::swap(rgba[i], rgba[i + 2u]);
    }
    ComHolder<IWICImagingFactory> factory;
    ComHolder<IWICBitmap> bitmap;
    ComHolder<IStream> stream;
    ComHolder<IWICBitmapEncoder> encoder;
    ComHolder<IWICBitmapFrameEncode> frame;
    ComHolder<IPropertyBag2> props;
    const UINT stride = width * 4u;
    const UINT bufferSize = static_cast<UINT>(rgba.size());
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.Out()));
    if (SUCCEEDED(hr)) {
        hr = factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGRA, stride, bufferSize,
                                             rgba.data(), bitmap.Out());
    }
    if (SUCCEEDED(hr)) {
        hr = CreateStreamOnHGlobal(nullptr, TRUE, stream.Out());
    }
    if (SUCCEEDED(hr)) {
        hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.Out());
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->CreateNewFrame(frame.Out(), props.Out());
    }
    if (SUCCEEDED(hr)) {
        hr = frame->Initialize(props.Get());
    }
    if (SUCCEEDED(hr)) {
        hr = frame->SetSize(width, height);
    }
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(hr)) {
        hr = frame->SetPixelFormat(&format);
    }
    if (SUCCEEDED(hr)) {
        hr = frame->WriteSource(bitmap.Get(), nullptr); // converts if the frame chose another format
    }
    if (SUCCEEDED(hr)) {
        hr = frame->Commit();
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Commit();
    }
    STATSTG stat = {};
    if (SUCCEEDED(hr)) {
        hr = stream->Stat(&stat, STATFLAG_NONAME);
    }
    HGLOBAL global = nullptr;
    if (SUCCEEDED(hr)) {
        hr = GetHGlobalFromStream(stream.Get(), &global);
    }
    if (FAILED(hr) || global == nullptr || stat.cbSize.QuadPart == 0u ||
        stat.cbSize.QuadPart > static_cast<ULONGLONG>(GlobalSize(global))) {
        LOG_WARN("Clipboard image: PNG encode failed hr=0x%08lx", static_cast<unsigned long>(hr));
        return false;
    }
    GlobalLockGuard lock(global);
    if (lock.Data() == nullptr) {
        return false;
    }
    outPng.assign(lock.Data(), lock.Data() + static_cast<std::size_t>(stat.cbSize.QuadPart));
    return true;
}

// RGBA8 in (swapped to BGRA in place), a complete PNG out. Runs on the worker and
// balances its own COM initialisation.
bool EncodePngWic(std::vector<unsigned char>& rgba, std::uint32_t width, std::uint32_t height,
                  std::vector<unsigned char>& outPng) {
    outPng.clear();
    if (rgba.size() > static_cast<std::size_t>(std::numeric_limits<UINT>::max())) {
        return false;
    }
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) {
        LOG_WARN("Clipboard image: CoInitializeEx failed hr=0x%08lx", static_cast<unsigned long>(init));
        return false;
    }
    const CoInitScope scope(SUCCEEDED(init));
    return EncodePngWicInitialized(rgba, width, height, outPng);
}

clipboard::ClipboardImageLimits ImageLimitsFrom(const ClipboardReadLimits& limits) {
    clipboard::ClipboardImageLimits imageLimits;
    imageLimits.MaxSide = limits.MaxImageSide;
    imageLimits.MaxPixels = limits.MaxImagePixels;
    return imageLimits;
}

ClipboardReadResult ReadFiles(ClipboardGuard& guard, const ClipboardReadLimits& limits) {
    std::vector<unsigned char> block;
    bool tooLarge = false;
    const bool copied = CopyClipboardBlock(CF_HDROP, kMaxDropBlockBytes, block, tooLarge);
    guard.Close();
    if (!copied) {
        return BlockError(tooLarge, "Too many files were copied.");
    }
    clipboard::DropFilesParse parsed = clipboard::ParseDropFilesBlock(block.data(), block.size(), limits.MaxFiles);
    if (!parsed.Ok) {
        return ErrorResult(parsed.Error.c_str());
    }
    ClipboardReadResult result;
    if (parsed.PathsUtf8.empty()) {
        if (parsed.Skipped > 0u) {
            return ErrorResult("The copied files could not be read.");
        }
        return result;
    }
    result.K = ClipboardReadResult::Kind::Files;
    result.FilePaths = std::move(parsed.PathsUtf8);
    result.SkippedFiles = parsed.Skipped;
    if (parsed.Skipped > 0u) {
        LOG_INFO("Clipboard read: %zu copied file entries skipped", parsed.Skipped);
    }
    return result;
}

ClipboardReadResult ReadPng(ClipboardGuard& guard, const ClipboardReadLimits& limits) {
    std::vector<unsigned char> block;
    bool tooLarge = false;
    const std::size_t cap = limits.MaxImageBytes > std::numeric_limits<std::size_t>::max()
                                ? std::numeric_limits<std::size_t>::max()
                                : static_cast<std::size_t>(limits.MaxImageBytes);
    const bool copied = CopyClipboardBlock(PngClipboardFormat(), cap, block, tooLarge);
    guard.Close();
    if (!copied) {
        return BlockError(tooLarge, "The clipboard image is too large.");
    }
    const clipboard::PngCheck check = clipboard::CheckPngBlob(block, ImageLimitsFrom(limits), limits.MaxImageBytes);
    if (!check.Ok) {
        return ErrorResult(check.Error.c_str());
    }
    ClipboardReadResult result;
    result.K = ClipboardReadResult::Kind::Image;
    result.PngBytes = std::move(block);
    return result;
}

std::size_t DibBlockCap(const ClipboardReadLimits& limits) {
    const std::uint64_t maxPixels = limits.MaxImagePixels;
    const std::uint64_t ceiling = static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
    if (maxPixels > (ceiling - kDibHeaderSlackBytes) / 4u) {
        return std::numeric_limits<std::size_t>::max();
    }
    return static_cast<std::size_t>(maxPixels * 4u) + kDibHeaderSlackBytes;
}

// Copies one DIB format and parses its header while the clipboard is open.
// False with outTooLarge / outInfo.Error set when the block is refused.
bool CopyAndParseDib(UINT format, const ClipboardReadLimits& limits, std::vector<unsigned char>& block,
                     clipboard::DibInfo& outInfo, bool& outTooLarge) {
    outInfo = clipboard::DibInfo();
    if (!FormatAvailable(format) || !CopyClipboardBlock(format, DibBlockCap(limits), block, outTooLarge)) {
        return false;
    }
    outInfo = clipboard::ParseDibHeader(block.data(), block.size(), ImageLimitsFrom(limits));
    return outInfo.Ok;
}

// CF_DIBV5 first (it carries alpha); the system synthesizes it from CF_DIB and
// CF_BITMAP, so a V5 block whose header is refused falls back to CF_DIB in the
// same open session before the image is given up.
ClipboardReadResult ReadDibPreferV5(ClipboardGuard& guard, const ClipboardReadLimits& limits) {
    std::vector<unsigned char> block;
    clipboard::DibInfo info;
    bool tooLarge = false;
    bool ok = CopyAndParseDib(CF_DIBV5, limits, block, info, tooLarge);
    if (!ok) {
        clipboard::DibInfo v5Info = info;
        const bool v5TooLarge = tooLarge;
        tooLarge = false;
        ok = CopyAndParseDib(CF_DIB, limits, block, info, tooLarge);
        if (!ok && info.Error.empty() && !tooLarge) {
            info = v5Info; // no usable CF_DIB: report why the V5 block was refused
            tooLarge = v5TooLarge;
        }
    }
    guard.Close();
    if (!ok) {
        if (!info.Error.empty()) {
            return ErrorResult(info.Error.c_str());
        }
        return BlockError(tooLarge, "The clipboard image is too large.");
    }
    std::vector<unsigned char> rgba;
    if (!clipboard::DibToRgba(block.data(), block.size(), info, rgba)) {
        return ErrorResult("The clipboard image could not be converted.");
    }
    block.clear();
    block.shrink_to_fit();
    ClipboardReadResult result;
    if (!EncodePngWic(rgba, info.Width, info.Height, result.PngBytes)) {
        return ErrorResult("The clipboard image could not be converted.");
    }
    if (static_cast<std::uint64_t>(result.PngBytes.size()) > limits.MaxImageBytes) {
        return ErrorResult("The clipboard image is too large.");
    }
    result.K = ClipboardReadResult::Kind::Image;
    return result;
}

ClipboardReadResult ReadOpenClipboard(ClipboardGuard& guard, const ClipboardReadLimits& limits) {
    if (FormatAvailable(CF_UNICODETEXT)) {
        return ClipboardReadResult(); // text: the text field pastes it
    }
    if (FormatAvailable(CF_HDROP)) {
        return ReadFiles(guard, limits);
    }
    if (FormatAvailable(PngClipboardFormat())) {
        return ReadPng(guard, limits);
    }
    if (FormatAvailable(CF_DIBV5) || FormatAvailable(CF_DIB)) {
        return ReadDibPreferV5(guard, limits);
    }
    return ClipboardReadResult();
}

class Win32ClipboardAttachmentSource final : public IClipboardAttachmentSource {
  public:
    ClipboardAttachmentProbe Probe() const override {
        // The system synthesizes CF_TEXT / CF_OEMTEXT from CF_UNICODETEXT and back,
        // and CF_DIB / CF_DIBV5 from CF_BITMAP, so these checks cover them.
        ClipboardAttachmentProbe probe;
        probe.HasText = FormatAvailable(CF_UNICODETEXT);
        probe.HasFiles = FormatAvailable(CF_HDROP);
        probe.HasImage = FormatAvailable(PngClipboardFormat()) || FormatAvailable(CF_DIBV5) || FormatAvailable(CF_DIB);
        return probe;
    }

    /* PILLAR2_WORKER_ONLY */ // est-latency: 1000ms typical; 30s when the owning app renders on demand and has hung
    ClipboardReadResult Read(const ClipboardReadLimits& limits) override {
        try {
            ClipboardGuard guard;
            if (!guard.Open()) {
                return ErrorResult("The clipboard is in use by another application. Try again.");
            }
            return ReadOpenClipboard(guard, limits);
        } catch (const std::bad_alloc&) {
            LOG_WARN("Clipboard read: out of memory");
            return ErrorResult("Not enough memory to read the clipboard.");
        } catch (const std::exception&) {
            LOG_WARN("Clipboard read: unexpected exception");
            return ErrorResult("The clipboard data could not be read.");
        }
    }
};

} // namespace

std::unique_ptr<IClipboardAttachmentSource> MakePlatformClipboardAttachmentSource() {
    return std::make_unique<Win32ClipboardAttachmentSource>();
}

} // namespace smatchet

#else // !_WIN32

namespace smatchet {
namespace {

class StubClipboardAttachmentSource final : public IClipboardAttachmentSource {
  public:
    ClipboardAttachmentProbe Probe() const override { return ClipboardAttachmentProbe(); }
    ClipboardReadResult Read(const ClipboardReadLimits&) override { return ClipboardReadResult(); }
};

} // namespace

std::unique_ptr<IClipboardAttachmentSource> MakePlatformClipboardAttachmentSource() {
    return std::make_unique<StubClipboardAttachmentSource>();
}

} // namespace smatchet

#endif // _WIN32
