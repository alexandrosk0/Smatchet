#pragma once

// ModelDownloader — Pattern A worker that streams a ggml whisper model from
// the huggingface mirror into `<userData>/whisper/<id>.bin`, with resumable
// `.partial` staging + post-completion SHA-256 verification.
// See docs/plans/shipped/whisper-dictation.md § Phase C / ModelDownloader.
// Consent contract — Start() refuses unless WhisperConsentGate::CanDownloadModel
// returns true (WhisperEnabled + fresh consent timestamp) for the TrackerConfig
// the caller passes in. Start() never reads the config from disk: UI callers
// stamp `cfg.WhisperConsentTimestampSec = NowEpochSec()` on their live config and
// pass it straight in (the host persists the change later through its debounced
// async save); a non-UI caller with no live config (the CLI command) passes
// `ConfigManager::Load()` itself.
// Threading — Start() spawns a single background thread via
// IAppThreading::LaunchBackgroundTask; UI-thread callers poll `GetProgress()`
// each frame for the progress bar. The app joins that thread when it closes, with
// no time limit, so WhisperPlugin::OnStop cancels every downloader first; Cancel()
// sets the shared cancel flag, which the worker reads before the transfer, several
// times a second during it (also while no byte arrives) and during verification.
// The worker writes to `<dest>.partial` and renames onto
// `<dest>` only after SHA-256 verification passes — a mid-flight crash
// leaves the partial file in place and the next Start() call resumes via
// the HTTP Range header.

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

class IAppThreading; // narrow AppController threading facet — see Commands/IAppThreading.h
struct TrackerConfig;

namespace smatchet {
namespace whisper {

namespace detail {

/// How the HTTP transfer of a model ended.
struct ModelFetchResult {
    std::uint64_t bytesWritten = 0; ///< size of the partial file, the resumed part included
    bool cancelled = false;         ///< stopped by the cancel flag; the partial file is kept
    std::string error;              ///< empty when the bytes are ready to verify
};

/// Streams `url` onto the end of `partialPath` (from its current size, through a Range request). Blocks:
/// worker thread only. `cancel` stops it within about a second even when the server sends nothing.
/// `onBytes` gets the running total after every chunk. The caller has checked `url` with `isAllowedUrl`;
/// the address a redirect landed on is checked with it here, and refused bytes are deleted. A cancel comes before that
/// check and keeps them; the checksum of the whole file rejects them later.
ModelFetchResult FetchModelToPartial(const std::string& url, const std::string& partialPath, const std::string& modelId,
                                     bool (*isAllowedUrl)(const std::string&), const std::atomic<bool>& cancel,
                                     const std::function<void(std::uint64_t)>& onBytes);

} // namespace detail

class ModelDownloader {
  public:
    enum class State {
        Idle,        ///< No download has been started, or Cancel() ran to completion.
        Downloading, ///< HTTP fetch in progress; `bytesReceived` advances.
        Verifying,   ///< Bytes complete; SHA-256 hashing the partial file.
        Complete,    ///< Verification passed; file renamed to its final path.
        Failed,      ///< Aborted with an error; see `Progress::error`.
        Cancelled    ///< User cancelled via Cancel(); partial preserved for resume.
    };

    struct Progress {
        State state = State::Idle;
        /// Bytes already written to the on-disk `.partial` file.
        std::uint64_t bytesReceived = 0;
        /// Total bytes the worker expects to receive once the response
        /// headers arrive. 0 until Content-Length is known (or if the
        /// server omitted it — rare on the huggingface mirror).
        std::uint64_t bytesExpected = 0;
        /// Last error string when state is Failed; empty otherwise.
        std::string error;
        /// Catalog id being fetched ("ggml-tiny.en" etc.). Empty when Idle.
        std::string modelId;
    };

    /// What GetProgress returns until the next Start: how an earlier download left it. Test code only.
    void SetProgressForTests(Progress progress);

    ModelDownloader();
    ~ModelDownloader();

    ModelDownloader(const ModelDownloader&) = delete;
    ModelDownloader& operator=(const ModelDownloader&) = delete;

    /// Starts a background fetch for `modelId` into `destDir` (e.g.
    /// `<userData>/whisper`). Refuses on:
    ///   - empty / unknown `modelId` (not in ModelCatalog),
    ///   - already-running fetch (use Cancel() first),
    ///   - failed consent check against `cfg` (caller is responsible for
    ///     stamping WhisperConsentTimestampSec on it; see header preamble).
    /// Checks run in that order, and the consent check runs before any
    /// filesystem access, so a refused call creates nothing on disk. `cfg`
    /// is only read, and only for the duration of the call.
    /// Returns true when the worker was successfully dispatched; the
    /// caller polls GetProgress() each frame to drive the UI. Returns
    /// false on validation / consent failure, with the reason in
    /// `outError` (also surfaced through Progress::error after Start).
    bool Start(IAppThreading& app, const TrackerConfig& cfg, const std::string& modelId, const std::string& destDir,
               std::string& outError);

    /// Thread-safe snapshot of the worker's current state. Cheap; the UI
    /// polls every ~1 frame for the progress bar.
    Progress GetProgress() const;

    /// Asks the running download to stop. Idempotent; safe to call from any
    /// thread and when no download is running. Returns immediately; the worker
    /// stops within about a second, keeping the partial file for a resume.
    void Cancel();

    /// Returns true when a worker thread is currently active (state ==
    /// Downloading or Verifying). Used by Preferences to disable the
    /// "Download" button while a fetch is in flight.
    bool IsRunning() const;

  private:
    struct Impl;

    // Worker-thread body for Start(). Streams the HTTP download to the
    // `.partial` file, verifies SHA-256, and renames onto the final path.
    // Co-owns `impl` so it outlives the ModelDownloader. Free of `this` —
    // static so the dispatched task never dereferences a destroyed owner.
    static void RunDownloadWorker(std::shared_ptr<Impl> impl, const std::string& url, const std::string& finalPath,
                                  const std::string& partialPath, const std::string& expectedSha,
                                  const std::string& modelId, std::shared_ptr<std::atomic<bool>> cancelAtom);

    // Post-download verify + rename phase: SHA-256 the completed `.partial`,
    // compare against `expectedSha`, then atomically rename onto `finalPath`.
    // Updates progress + the running flag through `impl`. Split out of
    // RunDownloadWorker to keep both halves under the size cap.
    static void FinalizeDownload(std::shared_ptr<Impl> impl, const std::string& finalPath,
                                 const std::string& partialPath, const std::string& expectedSha,
                                 const std::string& modelId, std::uint64_t bytesWritten,
                                 const std::atomic<bool>& cancel);
    // shared_ptr so the worker dispatched by Start() can co-own Impl until the
    // task exits, whichever of the two goes first. The destructor sets the cancel
    // flag, but both instances the app uses are function-local statics, destroyed
    // only after main() returned, long after the app joined the worker: it is
    // WhisperPlugin::OnStop that stops a download when the app closes.
    std::shared_ptr<Impl> impl_;
};

} // namespace whisper
} // namespace smatchet
