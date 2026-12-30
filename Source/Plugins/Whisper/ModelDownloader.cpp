// ModelDownloader — see header for design pointers. Pattern A worker:
// `Start` dispatches via IAppThreading::LaunchBackgroundTask, the worker
// streams bytes to disk through a cpr::WriteCallback (the cancel flag is polled
// there and in a cpr::ProgressCallback, which also runs while nothing arrives),
// then re-opens the completed partial for a streaming
// SHA-256 pass before renaming onto the final path.
// Resume support — write set is `<dest>/<id>.bin.partial`. On a fresh
// invocation we stat that file; if it exists with non-zero size we send
// `Range: bytes=<size>-` and append. SHA-256 is computed over the whole
// completed file regardless of how many resume legs it took.

#include "ModelDownloader.h"

#include "Commands/IAppThreading.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "ModelCatalog.h"
#include "ModelDownloadPolicy.h"
#include "WhisperConsentGate.h"

#include <cpr/cpr.h>
#include <ghc/filesystem.hpp>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <bcrypt.h>
#endif

namespace smatchet {
namespace whisper {

namespace {

#if defined(_WIN32)
// Streaming SHA-256 via Win32 BCrypt. Returns lowercase hex on success;
// empty string on failure or once `cancel` is set. Streams the file in 64 KiB chunks
// so a 500 MB model does not balloon RSS during verification.
std::string ComputeSha256HexBcryptStreaming(const std::string& path, const std::atomic<bool>& cancel) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    NTSTATUS s = ::BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (s != 0 || hAlg == nullptr) {
        return std::string();
    }
    struct AlgScope {
        BCRYPT_ALG_HANDLE h;
        ~AlgScope() {
            if (h != nullptr) {
                ::BCryptCloseAlgorithmProvider(h, 0);
            }
        }
    } algScope{hAlg};

    DWORD objLen = 0;
    DWORD copied = 0;
    s = ::BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen), sizeof(objLen), &copied, 0);
    if (s != 0 || objLen == 0) {
        return std::string();
    }
    std::vector<unsigned char> obj(objLen);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    s = ::BCryptCreateHash(hAlg, &hHash, obj.data(), objLen, nullptr, 0, 0);
    if (s != 0 || hHash == nullptr) {
        return std::string();
    }
    struct HashScope {
        BCRYPT_HASH_HANDLE h;
        ~HashScope() {
            if (h != nullptr) {
                ::BCryptDestroyHash(h);
            }
        }
    } hashScope{hHash};

    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) {
        return std::string();
    }
    std::vector<char> buf(64 * 1024);
    while (f) {
        if (cancel.load(std::memory_order_acquire)) {
            return std::string();
        }
        f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = f.gcount();
        if (got <= 0) {
            break;
        }
        s = ::BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buf.data()), static_cast<ULONG>(got), 0);
        if (s != 0) {
            return std::string();
        }
    }

    unsigned char digest[32];
    s = ::BCryptFinishHash(hHash, digest, sizeof(digest), 0);
    if (s != 0) {
        return std::string();
    }
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(64);
    for (std::size_t i = 0; i < 32; ++i) {
        out[2 * i + 0] = kHex[(digest[i] >> 4) & 0xF];
        out[2 * i + 1] = kHex[digest[i] & 0xF];
    }
    return out;
}
#else
// Non-Win32 placeholder — the Whisper plugin is gated to Windows builds
// (Source/Plugins/Whisper/CMakeLists.txt's WASAPI link list is `if(WIN32)`), but
// keep the symbol so a future cross-platform port has one fewer thing to
// stub. Returns empty so verification always fails.
std::string ComputeSha256HexBcryptStreaming(const std::string& /*path*/, const std::atomic<bool>& /*cancel*/) {
    return std::string();
}
#endif

std::string JoinPath(const std::string& dir, const std::string& name) {
    std::string out = dir;
    if (!out.empty() && out.back() != '/' && out.back() != '\\') {
        out.push_back('/');
    }
    out += name;
    return out;
}

bool EnsureDirectoryExists(const std::string& dir, std::string& outError) {
    if (dir.empty()) {
        outError = "model destination directory is empty";
        return false;
    }
    std::error_code ec;
    ghc::filesystem::create_directories(dir, ec);
    if (ec) {
        outError = "failed to create model directory: " + dir + " (" + ec.message() + ")";
        return false;
    }
    return true;
}

// Resume offset: size of an existing `<final>.partial`, or 0 to start from scratch.
std::uint64_t DetectResumeOffset(const std::string& partialPath) {
    std::error_code ec;
    const bool exists = ghc::filesystem::exists(partialPath, ec);
    if (!ec && exists) {
        const auto sz = ghc::filesystem::file_size(partialPath, ec);
        if (!ec) {
            return static_cast<std::uint64_t>(sz);
        }
    }
    return 0;
}

// Human-readable error string for a failed cpr download response.
std::string BuildHttpFetchError(const cpr::Response& resp) {
    std::string err = "HTTP fetch failed";
    if (!resp.error.message.empty()) {
        err += ": " + resp.error.message;
    } else if (resp.status_code > 0) {
        err += " (HTTP " + std::to_string(resp.status_code) + ")";
    }
    return err;
}

// Classify the network outcome of a completed (non-cancelled) transfer into a Failed-state
// error message, or empty when the bytes are safe to hand to SHA-256 verification. Drops
// the partial file on any failure so a later resume cannot append onto rejected bytes.
// Order: size-cap, then redirect host re-check (both security audit LOW), then HTTP status.
std::string ClassifyPostFetchFailure(const cpr::Response& resp, bool sizeExceeded, const std::string& partialPath,
                                     bool (*isAllowedUrl)(const std::string&), bool resumed) {
    auto dropPartial = [&partialPath]() {
        std::error_code rmEc;
        ghc::filesystem::remove(partialPath, rmEc);
    };
    if (sizeExceeded) {
        dropPartial();
        return "download exceeded the maximum model size cap";
    }
    // The effective URL libcurl landed on (after any 30x) must still be an allow-listed
    // https model host; the SHA-256 pass is the backstop, this gives an early rejection.
    if (!resp.url.str().empty() && !isAllowedUrl(resp.url.str())) {
        dropPartial();
        return "model download redirected to a non-allow-listed host";
    }
    if (resumed && resp.error.code == cpr::ErrorCode::OK && resp.status_code == 416) {
        // No byte after the ones on disk: an earlier run got the whole file and stopped before the
        // rename. Verification decides whether it is the right one.
        return std::string();
    }
    if (resp.error.code != cpr::ErrorCode::OK ||
        (resp.status_code != 200 && resp.status_code != 206 && resp.status_code != 0)) {
        return BuildHttpFetchError(resp);
    }
    return std::string();
}

} // namespace

namespace detail {

ModelFetchResult FetchModelToPartial(const std::string& url, const std::string& partialPath, const std::string& modelId,
                                     bool (*isAllowedUrl)(const std::string&), const std::atomic<bool>& cancel,
                                     const std::function<void(std::uint64_t)>& onBytes) {
    ModelFetchResult out;
    // Resume: if the partial file exists with non-zero size, append
    // via Range: bytes=<size>-. Else start from scratch. A 200 answer restarts the file (see writeCb).
    const std::uint64_t resumeFrom = DetectResumeOffset(partialPath);

    std::ios_base::openmode mode = std::ios::binary;
    mode |= (resumeFrom > 0) ? std::ios::app : std::ios::trunc;
    std::ofstream ofs(partialPath, mode);
    if (!ofs.is_open()) {
        out.error = "failed to open partial file for write: " + partialPath;
        return out;
    }
    out.bytesWritten = resumeFrom;
    onBytes(resumeFrom);

    cpr::Header headers{{"Accept", "application/octet-stream"},
                        {"User-Agent", std::string("SmatchetWhisper/") + modelId}};
    if (resumeFrom > 0) {
        headers["Range"] = "bytes=" + std::to_string(resumeFrom) + "-";
    }
    // Follow redirects (huggingface LFS bounces the resolve/main pointer to a CDN host) but
    // cap the hop count (limit 5) so a redirect loop cannot spin. cont_send_cred=false: we
    // send no credentials, but be explicit so a cross-host 30x never forwards any. The
    // streamed-size cap below and the post-fetch effective-host re-check bound the rest.
    const cpr::Redirect redirect(/*maximum=*/5L, /*follow=*/true, /*cont_send_cred=*/false,
                                 cpr::PostRedirectFlags::POST_ALL);
    bool sizeExceeded = false;

    // The status of the response whose body comes next (each redirect hop has its own status line).
    long bodyStatus = 0;
    const cpr::HeaderCallback headerCb{[&bodyStatus](const std::string& line, intptr_t /*userdata*/) -> bool {
        if (line.compare(0, 5, "HTTP/") == 0) {
            const std::size_t space = line.find(' ');
            bodyStatus = space == std::string::npos ? 0 : std::strtol(line.c_str() + space, nullptr, 10);
        }
        return true;
    }};

    bool atFirstByte = true;
    const cpr::WriteCallback writeCb{[&](const std::string& data, intptr_t /*sz*/) -> bool {
        if (cancel.load(std::memory_order_acquire)) {
            return false;
        }
        if (atFirstByte && resumeFrom > 0 && bodyStatus == 200) {
            // The server ignored the Range header and sends the file from its start.
            ofs.close();
            ofs.clear();
            ofs.open(partialPath, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) {
                return false;
            }
            out.bytesWritten = 0;
        }
        atFirstByte = false;
        // Size cap (security audit LOW): abort mid-stream if the running total crosses the
        // ceiling, so a redirect to an attacker host streaming an unbounded body cannot
        // exhaust disk before the SHA-256 pass would reject it.
        if (smatchet::whisper::policy::ExceedsModelSizeCap(out.bytesWritten + data.size())) {
            sizeExceeded = true;
            return false;
        }
        ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!ofs.good()) {
            return false;
        }
        out.bytesWritten += data.size();
        onBytes(out.bytesWritten);
        return true;
    }};
    // libcurl calls this about once a second even when no byte moves (connecting, or a server that
    // stalls), so a cancel does not wait for the next chunk.
    const cpr::ProgressCallback progressCb{
        [&cancel](cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t, intptr_t) -> bool {
            return !cancel.load(std::memory_order_acquire);
        }};

    // Keep total-timeout disabled (large models legitimately run > 2 min), but
    // add a low-speed floor so a stalled / zero-byte transfer aborts: if the
    // average rate stays below 1 byte/s for 30 s, libcurl ends the request.
    const cpr::Response resp = cpr::Get(cpr::Url{url}, headers, redirect, headerCb, writeCb, progressCb,
                                        cpr::ConnectTimeout{10000}, cpr::Timeout{0}, cpr::LowSpeed{1, 30});
    ofs.close();

    if (resp.status_code != 0 && resp.status_code != 200 && resp.status_code != 206) {
        // The bytes just written are the server's error page, not model data: take them off again, else the
        // next start would resume behind them.
        std::error_code ec;
        ghc::filesystem::resize_file(partialPath, resumeFrom, ec);
        if (ec) {
            LOG_WARN("ModelDownloader: cannot remove an error page from the partial file: %s", ec.message().c_str());
        }
        out.bytesWritten = resumeFrom;
    }
    // A transfer that completed just before the cancel still counts as cancelled: the caller wants to stop.
    out.cancelled = cancel.load(std::memory_order_acquire);
    if (out.cancelled) {
        return out;
    }
    out.error = ClassifyPostFetchFailure(resp, sizeExceeded, partialPath, isAllowedUrl, resumeFrom > 0);
    return out;
}

} // namespace detail

struct ModelDownloader::Impl {
    mutable std::mutex mu;
    Progress progress;
    std::shared_ptr<std::atomic<bool>> cancelAtom;
    std::atomic<bool> running{false};
};

ModelDownloader::ModelDownloader() : impl_(std::make_shared<Impl>()) {
    impl_->cancelAtom = std::make_shared<std::atomic<bool>>(false);
}

ModelDownloader::~ModelDownloader() {
    // The worker co-owns Impl, so it may outlive this object; tell it to stop.
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->cancelAtom->store(true, std::memory_order_release);
}

ModelDownloader::Progress ModelDownloader::GetProgress() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->progress;
}

void ModelDownloader::SetProgressForTests(Progress progress) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->progress = std::move(progress);
}

bool ModelDownloader::IsRunning() const { return impl_->running.load(std::memory_order_acquire); }

void ModelDownloader::Cancel() {
    {
        std::lock_guard<std::mutex> lock(impl_->mu); // Start sets both of these, possibly on another thread
        if (!impl_->running.load(std::memory_order_acquire)) {
            return;
        }
        impl_->cancelAtom->store(true, std::memory_order_release);
    }
    LOG_INFO("ModelDownloader::Cancel requested.");
}

bool ModelDownloader::Start(IAppThreading& app, const TrackerConfig& cfg, const std::string& modelId,
                            const std::string& destDir, std::string& outError) {
    outError.clear();
    if (modelId.empty()) {
        outError = "model id is empty";
        return false;
    }
    const smatchet::whisper::catalog::Entry* entry = smatchet::whisper::catalog::Find(modelId);
    if (entry == nullptr) {
        outError = "unknown model id: " + modelId;
        return false;
    }
    if (impl_->running.load(std::memory_order_acquire)) {
        outError = "model download is already running";
        return false;
    }

    // Consent gate — refuse unless the user clicked "Download + enable"
    // (or the equivalent Preferences button) within the freshness window.
    // The 30 s default matches the packet's "fresh consent" definition.
    // Evaluated against the caller's config, never the disk copy: Start runs
    // on the UI thread, where a config read would be synchronous file I/O.
    // It runs before any filesystem access so a refusal leaves nothing behind.
    {
        const std::int64_t now = smatchet::whisper::consent::NowEpochSec();
        if (!smatchet::whisper::consent::CanDownloadModel(cfg, now, 30)) {
            outError = "consent required: click 'Download + enable' in the Whisper banner or "
                       "Preferences first (stale consent timestamp)";
            return false;
        }
    }

    std::string ensureErr;
    if (!EnsureDirectoryExists(destDir, ensureErr)) {
        outError = ensureErr;
        return false;
    }

    // Refresh the progress snapshot and the cancel flag under the lock.
    const std::shared_ptr<std::atomic<bool>> cancelAtom = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (impl_->running.exchange(true, std::memory_order_acq_rel)) {
            outError = "model download is already running";
            return false;
        }
        impl_->cancelAtom = cancelAtom;
        impl_->progress = Progress();
        impl_->progress.state = State::Downloading;
        impl_->progress.modelId = modelId;
        impl_->progress.bytesExpected = entry->SizeBytes; // pre-headers estimate
    }
    const std::string url = entry->Url;
    const std::string finalPath = JoinPath(destDir, entry->Id + ".bin");
    const std::string partialPath = finalPath + ".partial";
    const std::string expectedSha = entry->Sha256;
    // Co-own Impl with the worker so destructor of ModelDownloader does not
    // invalidate mu/progress/running while the task is still running.
    std::shared_ptr<Impl> implPtr = impl_;

    app.LaunchBackgroundTask([implPtr, url, finalPath, partialPath, expectedSha, modelId, cancelAtom]() {
        RunDownloadWorker(implPtr, url, finalPath, partialPath, expectedSha, modelId, cancelAtom);
    });

    return true;
}

void ModelDownloader::RunDownloadWorker(std::shared_ptr<Impl> implPtr, const std::string& url,
                                        const std::string& finalPath, const std::string& partialPath,
                                        const std::string& expectedSha, const std::string& modelId,
                                        std::shared_ptr<std::atomic<bool>> cancelAtom) {
    auto setProgress = [&implPtr](State st, std::uint64_t got, std::uint64_t expected, const std::string& errMsg) {
        std::lock_guard<std::mutex> lock(implPtr->mu);
        implPtr->progress.state = st;
        if (got != 0) {
            implPtr->progress.bytesReceived = got;
        }
        if (expected != 0) {
            implPtr->progress.bytesExpected = expected;
        }
        implPtr->progress.error = errMsg;
    };
    auto finalize = [&implPtr](State st, const std::string& errMsg) {
        std::lock_guard<std::mutex> lock(implPtr->mu);
        implPtr->progress.state = st;
        implPtr->progress.error = errMsg;
    };

    // Host-pin (security audit LOW). Refuse before opening a socket if the catalog URL is
    // not an https huggingface host — a tampered catalog or a non-https URL must never reach
    // the network. Redirect targets are re-checked against the same allow-list below.
    if (!smatchet::whisper::policy::IsAllowedModelUrl(url)) {
        finalize(State::Failed, "refusing model download: URL is not an allow-listed https model host");
        implPtr->running.store(false, std::memory_order_release);
        LOG_WARN("ModelDownloader: rejected non-allow-listed model URL host (model=%s)", modelId.c_str());
        return;
    }

    detail::ModelFetchResult fetch;
    if (cancelAtom->load(std::memory_order_acquire)) {
        fetch.cancelled = true; // cancelled before this task got a thread: no request, no file
    } else {
        fetch = detail::FetchModelToPartial(url, partialPath, modelId, &smatchet::whisper::policy::IsAllowedModelUrl,
                                            *cancelAtom, [&implPtr](std::uint64_t total) {
                                                std::lock_guard<std::mutex> lock(implPtr->mu);
                                                implPtr->progress.bytesReceived = total;
                                            });
    }
    if (fetch.cancelled) {
        finalize(State::Cancelled, "download cancelled");
        implPtr->running.store(false, std::memory_order_release);
        LOG_INFO("ModelDownloader: cancelled at %llu bytes", static_cast<unsigned long long>(fetch.bytesWritten));
        return;
    }
    if (!fetch.error.empty()) {
        finalize(State::Failed, fetch.error);
        implPtr->running.store(false, std::memory_order_release);
        LOG_WARN("ModelDownloader: fetch rejected (model=%s): %s", modelId.c_str(), fetch.error.c_str());
        return;
    }

    setProgress(State::Verifying, fetch.bytesWritten, 0, std::string());
    FinalizeDownload(implPtr, finalPath, partialPath, expectedSha, modelId, fetch.bytesWritten, *cancelAtom);
}

void ModelDownloader::FinalizeDownload(std::shared_ptr<Impl> implPtr, const std::string& finalPath,
                                       const std::string& partialPath, const std::string& expectedSha,
                                       const std::string& modelId, std::uint64_t bytesWritten,
                                       const std::atomic<bool>& cancel) {
    auto finalize = [&implPtr](State st, const std::string& errMsg) {
        std::lock_guard<std::mutex> lock(implPtr->mu);
        implPtr->progress.state = st;
        implPtr->progress.error = errMsg;
    };

    // Verification pass.
    const std::string actualSha = ComputeSha256HexBcryptStreaming(partialPath, cancel);
    if (cancel.load(std::memory_order_acquire)) {
        finalize(State::Cancelled, "download cancelled"); // the complete partial stays: a resume only verifies it
        implPtr->running.store(false, std::memory_order_release);
        LOG_INFO("ModelDownloader: cancelled during verification (model=%s)", modelId.c_str());
        return;
    }
    if (actualSha.empty()) {
        finalize(State::Failed, "SHA-256 hashing failed (BCrypt unavailable or read error)");
        implPtr->running.store(false, std::memory_order_release);
        return;
    }
    if (actualSha != expectedSha) {
        // Hash mismatch — delete the partial so a future Start() does
        // not append onto corrupt bytes.
        std::error_code rmEc;
        ghc::filesystem::remove(partialPath, rmEc);
        finalize(State::Failed, std::string("SHA-256 mismatch (expected ") + expectedSha + ", got " + actualSha + ")");
        implPtr->running.store(false, std::memory_order_release);
        return;
    }

    // Atomic rename onto the final path. ghc::filesystem::rename
    // matches std::filesystem semantics — overwrites on Windows when
    // the target file exists.
    std::error_code mvEc;
    ghc::filesystem::rename(partialPath, finalPath, mvEc);
    if (mvEc) {
        finalize(State::Failed, "rename to final path failed: " + mvEc.message());
        implPtr->running.store(false, std::memory_order_release);
        return;
    }

    finalize(State::Complete, std::string());
    implPtr->running.store(false, std::memory_order_release);
    LOG_INFO("ModelDownloader: model %s ready at %s (%llu bytes)", modelId.c_str(), finalPath.c_str(),
             static_cast<unsigned long long>(bytesWritten));
}

} // namespace whisper
} // namespace smatchet
