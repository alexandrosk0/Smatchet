// WhisperPlugin — push-to-talk dictation plugin. See header for design
// pointers. Phase A registered `whisper.status`; Phase B adds the end-to-end
// cloud transcription smoke path via `whisper.transcribe-once`. Audio capture
// + cloud transcription + result reporting all run from the CLI thread (not
// the UI thread), so a synchronous handler is allowed here. The Phase E hotkey
// path will wrap Transcribe in AppController::LaunchBackgroundTask + post the
// result back via MainThreadDispatcher::PostToMainThread (Pattern A) to keep
// Pillar 2 compliance once invocation moves to a UI-frame-reachable surface.

#include "WhisperPlugin.h"

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/ParamBoundsPure.h"
#include "Commands/PathConfinement.h"
#include "ConfigManager.h"
#include "DictationInsertionRouter.h"
#include "GlobalHotkey_Win32.h"
#include "HotkeyParse.h"
#include "HotkeyTapLatch.h"
#include "Logger.h"
#include "MainThreadDispatcher.h"
#include "ModelCatalog.h"
#include "ModelDownloader.h"
#include "SilenceTrim.h"
#include "SmatchetLocalization.h"
#include "SmatchetLocalizedImGui.h"
#include "SmatchetToast.h"
#include "UiPerfMonitor.h"
#include "WavWriter.h"
#include "WhisperApiClient.h"
#include "WhisperApiKeyResolve.h"
#include "WhisperConsentGate.h"
#include "WhisperLocal.h"
#include "WhisperPreferencesPage.h"
#include "WhisperStopCheck.h"
#include "WhisperSetupBanner.h"
#include "WindowsAudioCapture.h"

#include <nlohmann/json.hpp>

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <exception>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

// Process-wide mock-transcription seam. Set by the
// `whisper-dictation-roundtrip` scenario to bypass real capture + transcription;
// the hotkey press/release path observes this and posts the canned text onto
// the UI thread after the requested delay. Mutex-guarded because the producer
// (UI-thread scenario) and the consumer (hook worker thread + LaunchBackgroundTask
// worker) race on the same string buffer.
std::mutex& MockMutex() {
    static std::mutex m;
    return m;
}
std::atomic<bool>& MockActiveAtom() {
    static std::atomic<bool> a{false};
    return a;
}
WhisperPlugin::MockTranscription& MockStorage() {
    static WhisperPlugin::MockTranscription m;
    return m;
}

} // namespace

void WhisperPlugin::SetMockTranscription(const WhisperPlugin::MockTranscription& mock) {
    std::lock_guard<std::mutex> lk(MockMutex());
    MockStorage() = mock;
    MockActiveAtom().store(true, std::memory_order_release);
    LOG_INFO("WhisperPlugin: mock transcription armed (text=\"%s\", delay=%lld ms)", mock.text.c_str(),
             static_cast<long long>(mock.delay.count()));
}

void WhisperPlugin::ClearMockTranscription() {
    std::lock_guard<std::mutex> lk(MockMutex());
    MockActiveAtom().store(false, std::memory_order_release);
    MockStorage() = WhisperPlugin::MockTranscription();
    LOG_INFO("WhisperPlugin: mock transcription cleared");
}

namespace {
std::atomic<bool> g_launchFailsForTests{false};
} // namespace

void WhisperPlugin::SetLaunchFailsForTests(bool fails) { g_launchFailsForTests.store(fails); }

bool WhisperPlugin::MockTranscriptionActive() { return MockActiveAtom().load(std::memory_order_acquire); }

WhisperPlugin::MockTranscription WhisperPlugin::CurrentMockTranscription() {
    std::lock_guard<std::mutex> lk(MockMutex());
    return MockStorage();
}

// --- Phase E state struct definition ---
// Out-of-class definition of the WhisperPlugin::PhaseEState nested struct,
// hoisted to the top of the TU so every anonymous-namespace command builder
// + worker helper below sees the complete type. The struct itself is opaque
// to consumers outside Source/Plugins/Whisper/ — the gating-OFF build never visits
// this TU.

struct WhisperPlugin::PhaseEState {
    // Held for the whole of a press, a release and OnStop's end of the capture: the hook thread, a command and the
    // workers that end a cancelled or too long clip all come here, and stopping the microphone takes a moment. Guards
    // `app`, `capture` and the flags below against a step of one falling into another. The UI thread takes it only in
    // OnStart, OnStop, the simulate-* test commands and a cancel for which no thread could be started, and nobody holds
    // it while joining the hook thread, which takes it too.
    std::mutex clipMutex;

    AppController* app = nullptr; // written on the UI thread; null while the plugin is stopped
    smatchet::whisper::GlobalHotkey_Win32 hotkey;
    smatchet::whisper::WindowsAudioCapture capture;

    // Guard against re-entrant capture: a stuck hook (very rare) can in
    // theory fire onPress while the previous press is still draining. The
    // atomic gates the start path; the release path only runs when the
    // start path observed the flip.
    std::atomic<bool> captureActive{false};

    // The clip was started on the canned transcription, not on the microphone. It ends the way it started, whatever was
    // armed or cleared meanwhile.
    std::atomic<bool> mockClip{false};

    // One-flight transcription dispatch. Set on press, cleared once the
    // release worker has posted insertion (or given up). Prevents two
    // hotkey rounds racing two worker pipelines.
    std::atomic<bool> transcribeInFlight{false};

    // The commands point into this struct, which a stop and a new start keep: they are registered once.
    bool commandsRegistered = false;

    // Tap to start and stop (cfg.WhisperTapToToggle).
    smatchet::whisper::HotkeyTapLatch tapLatch;
};

namespace {

// Resolve the on-disk model path. Phase A only reads the path; no download is
// performed (model fetch lands in Phase C). Returns false when the platform
// shared user-data dir is unavailable.
bool ResolveLocalModelPresent(const TrackerConfig& cfg) {
    const std::string sharedDir = ConfigManager::GetPlatformSharedUserDataDirectory();
    if (sharedDir.empty()) {
        return false;
    }
    const std::string modelName = cfg.WhisperModel.empty() ? std::string("ggml-base.en") : cfg.WhisperModel;
    const std::string modelPath = sharedDir + "/whisper/" + modelName + ".bin";
    std::error_code ec;
    return ghc::filesystem::exists(modelPath, ec);
}

// Map cfg.AiProviderKind (enum-as-int) to the lowercase string the Whisper
// key fallback rule keys on ("openai" / "anthropic" / ...). Mirrors
// AiClientFactory::ProviderToString without dragging the AiClientFactory TU
// into this plugin's link set. Unknown enum values map to empty -> Whisper
// fallback rule returns no key (safe default).
std::string ProviderEnumKindToString(int kind) {
    switch (kind) {
    case 0:
        return "openai";
    case 1:
        return "anthropic";
    case 2:
        return "ollama-openai";
    case 3:
        return "ollama-native";
    default:
        return std::string();
    }
}

std::string ResolveWhisperKeyFromConfig(const TrackerConfig& cfg) {
#if defined(SMATCHET_WITH_WHISPER)
    const std::string providerStr = ProviderEnumKindToString(cfg.AiProviderKind);
    return smatchet::whisper::pure::ResolveWhisperApiKey(cfg.WhisperApiKey, providerStr, cfg.AiApiKey);
#else
    (void)cfg;
    return std::string();
#endif
}

// Read a WAV file from disk into a byte buffer. No format validation — the
// caller (WhisperApiClient) trusts the multipart content-type and Whisper's
// server-side decoder. Returns false on stat failure / read truncation.
bool ReadWavFile(const std::string& path, std::vector<std::uint8_t>& out, std::string& outError) {
    std::error_code ec;
    if (!ghc::filesystem::exists(path, ec)) {
        outError = "WAV file not found: " + path;
        return false;
    }
    /* PILLAR2_WORKER_ONLY */ // est-latency: ~100ms — sole call site is whisper.transcribe-once handler (AsyncSafe =
                              // true, CLI worker thread).
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        outError = "failed to open WAV file: " + path;
        return false;
    }
    f.seekg(0, std::ios::end);
    const std::streampos sz = f.tellg();
    if (sz <= 0) {
        outError = "WAV file is empty: " + path;
        return false;
    }
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(sz));
    f.read(reinterpret_cast<char*>(out.data()), sz);
    if (!f) {
        outError = "WAV file read truncated: " + path;
        return false;
    }
    return true;
}

smatchet::cmd::Command BuildStatusCommand(WhisperPlugin::PhaseEState* state) {
    using smatchet::cmd::Command;
    using smatchet::cmd::CommandContext;
    using smatchet::cmd::CommandResult;

    Command c;
    c.Name = "whisper.status";
    c.Category = "whisper";
    c.Summary = "Report the Whisper dictation plugin's runtime status (no audio access).";
    c.Description = "Returns a JSON blob with: `enabled` (bool — runtime opt-in flag from "
                    "ConfigManager.WhisperEnabled), `mode` (string — auto|local|cloud), "
                    "`model_present` (bool — whether the configured local model file exists on "
                    "disk), `setup_completed` (bool — whether the user has seen and answered "
                    "the first-run setup dialog), `api_key_resolved` (bool — whether the "
                    "5-row API-key fallback rule produces a non-empty key), `is_recording` (bool "
                    "— live Phase E push-to-talk capture state), and `hotkey_registered` (bool — "
                    "whether the global hotkey listener is currently installed). Read-only, no "
                    "side effects.";
    c.Destructive = false;
    c.Idempotent = true;
    c.AsyncSafe = true;
    c.DryRunSupported = false;
    c.Handler = [state](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) -> CommandResult {
        const TrackerConfig cfg = ConfigManager::Load();
        nlohmann::json out;
        out["enabled"] = cfg.WhisperEnabled;
        out["mode"] = cfg.WhisperMode.empty() ? std::string("auto") : cfg.WhisperMode;
        out["model_present"] = ResolveLocalModelPresent(cfg);
        out["setup_completed"] = cfg.WhisperSetupCompleted;
        out["api_key_resolved"] = !ResolveWhisperKeyFromConfig(cfg).empty();
        // Surface whether whisper.cpp was linked into this build (sub-option
        // SMATCHET_WHISPER_LOCAL_BACKEND). Lets consumers distinguish
        // "model file missing on disk" from "local backend stub".
        out["local_backend"] = smatchet::whisper::WhisperLocal::BackendBuildState();
        out["is_recording"] = g_dictationRouter.IsRecording();
        out["hotkey_registered"] = state != nullptr && state->hotkey.IsRegistered();
        return CommandResult::Success(std::move(out));
    };
    return c;
}

// --- Phase C additions: model download / progress / cancel + local mode. ---
// A single ModelDownloader instance is owned at file scope so download state
// survives a CLI re-invocation (the user issues `whisper.download-model` and
// then `whisper.model-progress` repeatedly on the same process). The setup
// banner has its own instance (WhisperSetupBanner.cpp); banner vs.
// CLI are intentionally distinct so the banner is not interrupted by a CLI
// poll that happens to land on the same model.

smatchet::whisper::ModelDownloader& PluginOwnedDownloader() {
    static smatchet::whisper::ModelDownloader d;
    return d;
}

const char* DownloaderStateToString(smatchet::whisper::ModelDownloader::State st) {
    using State = smatchet::whisper::ModelDownloader::State;
    switch (st) {
    case State::Idle:
        return "Idle";
    case State::Downloading:
        return "Downloading";
    case State::Verifying:
        return "Verifying";
    case State::Complete:
        return "Complete";
    case State::Failed:
        return "Failed";
    case State::Cancelled:
        return "Cancelled";
    }
    return "Unknown";
}

std::string ResolveWhisperModelDir() {
    const std::string sharedDir = ConfigManager::GetPlatformSharedUserDataDirectory();
    if (sharedDir.empty()) {
        return std::string();
    }
    std::string out = sharedDir;
    if (!out.empty() && out.back() != '/' && out.back() != '\\') {
        out.push_back('/');
    }
    out += "whisper";
    return out;
}

smatchet::cmd::Command BuildDownloadModelCommand() {
    using smatchet::cmd::Command;
    using smatchet::cmd::CommandContext;
    using smatchet::cmd::CommandResult;
    using smatchet::cmd::ErrorCode;
    using smatchet::cmd::ParamSpec;
    using smatchet::cmd::ParamType;

    Command c;
    c.Name = "whisper.download-model";
    c.Category = "whisper";
    c.Summary = "Download a Whisper ggml model from the huggingface mirror to <userData>/whisper/<id>.bin.";
    c.Description = "Pattern A worker; returns immediately with {started: bool, model, url}. Poll "
                    "`whisper.model-progress` for {state, bytes_received, bytes_expected, error}. Cancel "
                    "via `whisper.cancel-download`. Requires fresh consent: the caller stamps "
                    "cfg.WhisperConsentTimestampSec via the setup banner / Preferences first. SHA-256 "
                    "verified against the catalog hash before the partial is renamed onto the final path.";
    c.Destructive = false;
    c.Idempotent = false;
    c.AsyncSafe = true;
    c.DryRunSupported = false;

    ParamSpec nameParam;
    nameParam.Name = "name";
    nameParam.Type = ParamType::String;
    nameParam.Required = true;
    nameParam.Description = "Model id (ggml-tiny.en | ggml-base.en | ggml-small.en).";
    c.Params = {std::move(nameParam)};

    c.Handler = [](const nlohmann::json& args, const CommandContext& ctx) -> CommandResult {
        const std::string modelId = args.value("name", std::string());
        if (modelId.empty()) {
            return CommandResult::Failure(ErrorCode::ValidationError, "--name is required");
        }
        const smatchet::whisper::catalog::Entry* e = smatchet::whisper::catalog::Find(modelId);
        if (e == nullptr) {
            return CommandResult::Failure(ErrorCode::ValidationError, "unknown model id: " + modelId);
        }
        const std::string destDir = ResolveWhisperModelDir();
        if (destDir.empty()) {
            return CommandResult::Failure(ErrorCode::HandlerError, "platform shared user-data directory unavailable");
        }
        if (ctx.Threading == nullptr) {
            return CommandResult::Failure(ErrorCode::HandlerError, "AppController unavailable");
        }
        std::string err;
        // Command handlers run off the UI thread, so reading the persisted config here is allowed.
        // The caller stamped the consent timestamp through the banner / Preferences first.
        const TrackerConfig cfg = ConfigManager::Load();
        if (!PluginOwnedDownloader().Start(*ctx.Threading, cfg, modelId, destDir, err)) {
            return CommandResult::Failure(ErrorCode::HandlerError, err);
        }
        nlohmann::json out;
        out["started"] = true;
        out["model"] = modelId;
        out["url"] = e->Url;
        return CommandResult::Success(std::move(out));
    };
    return c;
}

smatchet::cmd::Command BuildModelProgressCommand() {
    using smatchet::cmd::Command;
    using smatchet::cmd::CommandContext;
    using smatchet::cmd::CommandResult;

    Command c;
    c.Name = "whisper.model-progress";
    c.Category = "whisper";
    c.Summary = "Snapshot of the active model download (state + bytes received / expected).";
    c.Description = "Returns {state: Idle|Downloading|Verifying|Complete|Failed|Cancelled, bytes_received, "
                    "bytes_expected, error, model}. Cheap; safe to poll at UI frame rate.";
    c.Destructive = false;
    c.Idempotent = true;
    c.AsyncSafe = true;
    c.DryRunSupported = false;
    c.Handler = [](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) -> CommandResult {
        const auto prog = PluginOwnedDownloader().GetProgress();
        nlohmann::json out;
        out["state"] = DownloaderStateToString(prog.state);
        out["bytes_received"] = static_cast<std::int64_t>(prog.bytesReceived);
        out["bytes_expected"] = static_cast<std::int64_t>(prog.bytesExpected);
        out["error"] = prog.error;
        out["model"] = prog.modelId;
        return CommandResult::Success(std::move(out));
    };
    return c;
}

smatchet::cmd::Command BuildCancelDownloadCommand() {
    using smatchet::cmd::Command;
    using smatchet::cmd::CommandContext;
    using smatchet::cmd::CommandResult;

    Command c;
    c.Name = "whisper.cancel-download";
    c.Category = "whisper";
    c.Summary = "Cancel an in-flight Whisper model download; partial file is preserved for resume.";
    c.Description = "Flips the worker's cancel atom. Returns {cancelled: true}. Idempotent — safe to call "
                    "when no download is running.";
    c.Destructive = false;
    c.Idempotent = true;
    c.AsyncSafe = true;
    c.DryRunSupported = false;
    c.Handler = [](const nlohmann::json& /*args*/, const CommandContext& /*ctx*/) -> CommandResult {
        PluginOwnedDownloader().Cancel();
        nlohmann::json out;
        out["cancelled"] = true;
        return CommandResult::Success(std::move(out));
    };
    return c;
}

// Resolve the effective backend for whisper.transcribe-once from the requested
// `mode` + on-disk model presence. Returns a CommandResult::Failure when the
// requested mode can't be satisfied (e.g. `local` with no model); on success
// `outEffectiveMode` is set and the returned result is unused by the caller.
// `outOk` distinguishes "resolved" from "early-failure".
smatchet::cmd::CommandResult ResolveTranscribeOnceMode(const std::string& mode, const TrackerConfig& cfg,
                                                       const std::string& modelDir, std::string& outEffectiveMode,
                                                       std::string& outModelName, bool& outOk) {
    using smatchet::cmd::CommandResult;
    using smatchet::cmd::ErrorCode;
    outOk = false;

    // Phase C mode-router decision tree (see docs/plans/shipped/whisper-dictation.md
    // § Mode router decision tree). `auto` prefers local-if-present, else
    // falls back to cloud. `local` is hard-gated on a present model. `cloud`
    // unconditionally takes the cloud path. Cloud-on-fallback after a local
    // failure is handled at the higher Phase E layer; CLI is one-shot.
    // Mirror the streaming path's empty-model fallback (ResolveLocalModelPresent
    // / Transcribe both default an empty cfg.WhisperModel to "ggml-base.en").
    // Without this, an empty WhisperModel made auto/local probe a bogus
    // "<dir>/.bin" path and never resolve to local. Resolve the effective name
    // once and use it for both the presence probe and the on-disk model path.
    outModelName = cfg.WhisperModel.empty() ? std::string("ggml-base.en") : cfg.WhisperModel;
    const bool localPresent = smatchet::whisper::catalog::IsModelPresent(outModelName, modelDir);
    if (mode == "cloud") {
        outEffectiveMode = "cloud";
    } else if (mode == "local") {
        if (!localPresent) {
            return CommandResult::Failure(ErrorCode::ValidationError, "local mode requires a downloaded model; run "
                                                                      "whisper.download-model --name <id> first");
        }
        outEffectiveMode = "local";
    } else { // auto
        outEffectiveMode = localPresent ? "local" : "cloud";
    }
    outOk = true;
    return CommandResult::Success(nlohmann::json::object());
}

// Acquire the audio payload for whisper.transcribe-once — either by reading the
// `--file` WAV from disk or by capturing `--seconds` of mic audio. Fills
// `outWav` (always) + `outPcm` / `outSamples` (capture path only). Returns a
// CommandResult::Failure on any acquisition error; `outOk` is true on success.
smatchet::cmd::CommandResult AcquireTranscribeOnceAudio(const nlohmann::json& args, std::vector<std::uint8_t>& outWav,
                                                        std::vector<std::int16_t>& outPcm, std::size_t& outSamples,
                                                        bool& outOk) {
    using smatchet::cmd::CommandResult;
    using smatchet::cmd::ErrorCode;
    outOk = false;
    outSamples = 0;

    const std::string filePath = args.value("file", std::string());
    if (!filePath.empty()) {
        // SECURITY: `file` is caller-supplied and whisper.transcribe-once is reachable
        // from the MCP command surface. Confine the read under a dedicated
        // <userData>/whisper-import/ subdir — not the user-data root, which holds
        // smatchet_config.json and other state a caller has no business exfiltrating to
        // the cloud transcription endpoint. transcribe-once is a smoke/diagnostic path,
        // so a dedicated import directory is the right blast radius.
        std::string resolvedPath, confineErr;
        if (!smatchet::cmd::ConfinePathUnderSubdir(ConfigManager::GetUserDataDirectory(), "whisper-import", filePath,
                                                   resolvedPath, confineErr)) {
            return CommandResult::Failure(ErrorCode::ValidationError, "transcribe-once --file rejected: " + confineErr);
        }
        // Only accept .wav — ReadWavFile expects PCM WAV, and refusing other extensions
        // keeps a caller from coaxing the diagnostic path into shipping arbitrary bytes.
        {
            std::string ext = ghc::filesystem::path(resolvedPath).extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (ext != ".wav") {
                return CommandResult::Failure(ErrorCode::ValidationError, "transcribe-once --file must be a .wav file");
            }
        }
        // Fail closed before the file can reach the cloud path: require a regular file
        // (not a fifo/device/dir) and a successful stat. A diagnostic WAV is small, so a
        // stat error or oversize is rejected rather than silently allowed through.
        std::error_code typeEc;
        if (!ghc::filesystem::is_regular_file(resolvedPath, typeEc) || typeEc) {
            return CommandResult::Failure(ErrorCode::ValidationError,
                                          "transcribe-once --file must be a regular .wav file");
        }
        std::error_code sizeEc;
        const auto fileSize = ghc::filesystem::file_size(resolvedPath, sizeEc);
        constexpr std::uintmax_t kMaxTranscribeWavBytes = 256ull * 1024ull * 1024ull;
        if (sizeEc) {
            return CommandResult::Failure(ErrorCode::ValidationError, "transcribe-once --file could not be statted");
        }
        if (fileSize > kMaxTranscribeWavBytes) {
            return CommandResult::Failure(ErrorCode::ValidationError,
                                          "transcribe-once --file exceeds the 256 MiB limit");
        }
        std::string err;
        if (!ReadWavFile(resolvedPath, outWav, err)) {
            return CommandResult::Failure(ErrorCode::HandlerError, err);
        }
        // Confirm the RIFF/WAVE container so a non-audio file merely renamed `.wav`
        // cannot be shipped to the cloud transcription endpoint.
        const bool hasWavMagic =
            outWav.size() >= 12 && outWav[0] == static_cast<std::uint8_t>('R') &&
            outWav[1] == static_cast<std::uint8_t>('I') && outWav[2] == static_cast<std::uint8_t>('F') &&
            outWav[3] == static_cast<std::uint8_t>('F') && outWav[8] == static_cast<std::uint8_t>('W') &&
            outWav[9] == static_cast<std::uint8_t>('A') && outWav[10] == static_cast<std::uint8_t>('V') &&
            outWav[11] == static_cast<std::uint8_t>('E');
        if (!hasWavMagic) {
            return CommandResult::Failure(ErrorCode::ValidationError, "transcribe-once --file is not a WAV file");
        }
        outOk = true;
        return CommandResult::Success(nlohmann::json::object());
    }

    const int seconds = args.value("seconds", 5);
    if (seconds <= 0 || seconds > 600) {
        return CommandResult::Failure(ErrorCode::ValidationError, "seconds must be in (0, 600]");
    }
    smatchet::whisper::WindowsAudioCapture cap;
    std::string err;
    if (!cap.Start(err)) {
        return CommandResult::Failure(ErrorCode::HandlerError, std::string("audio capture start failed: ") + err);
    }
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    cap.Stop();
    if (!cap.DrainCapturedPcm(outPcm)) {
        return CommandResult::Failure(ErrorCode::HandlerError,
                                      "no audio captured (mic permission denied or no default device)");
    }
    outSamples = outPcm.size();
    outWav = smatchet::whisper::pure::EncodeWav(outPcm, smatchet::whisper::WindowsAudioCapture::kCaptureSampleRate,
                                                smatchet::whisper::WindowsAudioCapture::kCaptureChannels);
    outOk = true;
    return CommandResult::Success(nlohmann::json::object());
}

// Handler body for whisper.transcribe-once. Routes mode, resolves the API key +
// consent (cloud path), acquires audio, runs the single transcription, and
// shapes the {text, elapsed_ms, mode, captured_samples} success payload.
smatchet::cmd::CommandResult RunTranscribeOnce(const nlohmann::json& args) {
    using smatchet::cmd::CommandResult;
    using smatchet::cmd::ErrorCode;

    const std::string mode = args.value("mode", std::string("cloud"));
    const TrackerConfig cfg = ConfigManager::Load();
    const std::string modelDir = ResolveWhisperModelDir();

    std::string effectiveMode;
    std::string effectiveModelName;
    bool modeOk = false;
    CommandResult modeRes = ResolveTranscribeOnceMode(mode, cfg, modelDir, effectiveMode, effectiveModelName, modeOk);
    if (!modeOk) {
        return modeRes;
    }

    std::string apiKey;
    if (effectiveMode == "cloud") {
        apiKey = ResolveWhisperKeyFromConfig(cfg);
        if (apiKey.empty()) {
            return CommandResult::Failure(ErrorCode::ValidationError,
                                          "no API key available - set WhisperApiKey or AiApiKey (provider=openai)");
        }
        // Phase C consent invariant #3 — no cloud API call without
        // explicit opt-in. The CLI smoke command is exempt in Phase B
        // because there was no opt-in surface; now that the banner +
        // Preferences exist, the gate is the same one the Phase E hotkey
        // path will use. The CLI consent bypass is removed.
        if (!smatchet::whisper::consent::CanCallCloudApi(cfg, apiKey)) {
            return CommandResult::Failure(ErrorCode::ValidationError,
                                          "consent required: enable Whisper dictation via the setup banner or "
                                          "Preferences first");
        }
    }

    std::vector<std::uint8_t> wavBytes;
    std::vector<std::int16_t> capturedPcm; // populated on capture path only
    std::size_t capturedSamples = 0;
    bool audioOk = false;
    CommandResult audioRes = AcquireTranscribeOnceAudio(args, wavBytes, capturedPcm, capturedSamples, audioOk);
    if (!audioOk) {
        return audioRes;
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::string text;
    std::string err;
    bool ok = false;

    if (effectiveMode == "local") {
        if (capturedPcm.empty()) {
            // --file input to local mode is intentionally out of scope for
            // Phase C — we don't ship a WAV decoder yet. Use captured audio
            // or `--mode cloud` for file input.
            return CommandResult::Failure(
                ErrorCode::ValidationError,
                "local mode currently only accepts captured audio (omit --file). A WAV decoder "
                "for --file lands with the Phase D scenario harness.");
        }
        const std::string modelPath = modelDir + "/" + effectiveModelName + ".bin";
        smatchet::whisper::WhisperLocal local;
        std::string loadErr;
        if (!local.LoadModel(modelPath, loadErr)) {
            return CommandResult::Failure(ErrorCode::HandlerError, std::string("local model load failed: ") + loadErr);
        }
        ok = local.Transcribe(capturedPcm, text, err);
    } else {
        if (wavBytes.empty()) {
            return CommandResult::Failure(ErrorCode::HandlerError, "WAV payload is empty");
        }
        smatchet::whisper::WhisperApiClient client;
        ok = client.Transcribe(wavBytes, apiKey, text, err);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const long long elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    if (!ok) {
        // ErrorCode::HandlerError for transport / HTTP / parse / local — surface
        // the redacted error message the inner client assembled.
        return CommandResult::Failure(ErrorCode::HandlerError, err);
    }

    nlohmann::json out;
    out["text"] = text;
    out["elapsed_ms"] = elapsedMs;
    out["mode"] = effectiveMode;
    out["captured_samples"] = static_cast<std::int64_t>(capturedSamples);
    return CommandResult::Success(std::move(out));
}

smatchet::cmd::Command BuildTranscribeOnceCommand() {
    using smatchet::cmd::Command;
    using smatchet::cmd::CommandContext;
    using smatchet::cmd::CommandResult;
    using smatchet::cmd::ErrorCode;
    using smatchet::cmd::ParamSpec;
    using smatchet::cmd::ParamType;

    Command c;
    c.Name = "whisper.transcribe-once";
    c.Category = "whisper";
    c.Summary = "Capture audio (or read a WAV) and run a single cloud transcription via OpenAI Whisper.";
    c.Description = "Runs one transcription. With `--file`, reads a WAV from disk and skips capture. Without "
                    "`--file`, captures from the default Windows microphone for `--seconds` (default 5) then "
                    "transcribes. `--mode cloud` is the only mode supported in Phase B; `local` is rejected "
                    "with a clear error; `auto` falls back to cloud. API key resolution mirrors the 5-row "
                    "fallback rule in docs/plans/shipped/whisper-dictation.md § API key fallback rule. On success "
                    "returns `{text, elapsed_ms, mode, captured_samples}`; on failure returns a Failure "
                    "result with the transport / parse / key error.";
    c.Destructive = false;
    c.Idempotent = false;
    c.AsyncSafe = true; // synchronous handler; runs on the CLI thread
    c.DryRunSupported = false;

    ParamSpec fileParam;
    fileParam.Name = "file";
    fileParam.Type = ParamType::String;
    fileParam.Required = false;
    fileParam.Description = "Optional path to a WAV file. When supplied, skips audio capture.";
    ParamSpec secondsParam;
    secondsParam.Name = "seconds";
    secondsParam.Type = ParamType::Int;
    secondsParam.Required = false;
    secondsParam.Description = "Capture duration in seconds when --file is not used (default 5).";
    secondsParam.Default = std::make_shared<nlohmann::json>(5);
    ParamSpec modeParam;
    modeParam.Name = "mode";
    modeParam.Type = ParamType::String;
    modeParam.Required = false;
    modeParam.Description = "Backend selection. Phase B only honours 'cloud'; 'local' is rejected.";
    modeParam.Default = std::make_shared<nlohmann::json>("cloud");
    modeParam.Enum = {"cloud", "auto", "local"};
    c.Params = {std::move(fileParam), smatchet::cmd::BoundedToInt(std::move(secondsParam)), std::move(modeParam)};

    c.Handler = [](const nlohmann::json& args, const CommandContext& ctx) -> CommandResult {
        // CPP_CODE_AUDIT.md #15: consent::CanCaptureMic only checks Whisper is enabled +
        // set up — it has no notion of WHO is asking. Without `--file`, this command starts
        // real WASAPI mic capture, and it's reachable from the loopback MCP surface with no
        // hotkey press or visible prompt: a local MCP client could silently record up to 600 s
        // of audio. Gate the capture path (not `--file`, which is separately confined) behind
        // the person at this computer — an MCP client or a script must go through `--file` instead.
        const bool isCapturePath = args.value("file", std::string()).empty();
        if (isCapturePath && smatchet::cmd::IsRemoteControl(ctx)) {
            return CommandResult::Failure(ErrorCode::ValidationError,
                                          "whisper.transcribe-once mic capture is not available to MCP clients or "
                                          "scripts — pass --file to transcribe a WAV instead.");
        }
        return RunTranscribeOnce(args);
    };

    return c;
}

// Run the transcription pipeline for a buffer of int16 PCM captured by the
// Phase E hotkey path. Worker-thread only — never call from UI. Handles the
// same mode-router + consent + key-resolution branches as
// `whisper.transcribe-once` but factored out so the hotkey path doesn't
// duplicate ~100 LOC.
// Returns true + populates `outText` on success; returns false + sets
// `outError` on any failure (consent denied, no API key, no model, HTTP
// error, etc). All branches log so a user-reported "nothing happened on
// release" has a single grep target.
// `stop` ends the transcription early, as a failure.
bool RunTranscriptionPipeline_Worker(const std::vector<std::int16_t>& capturedPcm,
                                     const smatchet::whisper::StopCheck& stop, std::string& outText,
                                     std::string& outError) {
    outText.clear();
    outError.clear();
    if (capturedPcm.empty()) {
        outError = "no audio captured (release fired before any frames arrived)";
        return false;
    }

    const TrackerConfig cfg = ConfigManager::Load();
    if (!smatchet::whisper::consent::CanCaptureMic(cfg)) {
        outError = "consent required: voice dictation was switched off while the clip was recorded";
        return false;
    }

    // Phase F audio-shaping pass — trim leading/trailing silence (when
    // WhisperTrim is on) and clamp to WhisperMaxClipSec seconds. Both steps
    // run on the captured PCM before mode routing so cloud payload + local
    // inference both see the same shaped buffer. Pure helpers; cheap (< 1 ms
    // on 10 s clips at 16 kHz).
    std::vector<std::int16_t> shapedPcm = capturedPcm;
    if (cfg.WhisperTrim) {
        shapedPcm = smatchet::whisper::pure::TrimLeadingTrailingSilence(
            shapedPcm, smatchet::whisper::WindowsAudioCapture::kCaptureSampleRate);
    }
    if (cfg.WhisperMaxClipSec > 0) {
        const std::size_t maxSamples =
            static_cast<std::size_t>(cfg.WhisperMaxClipSec) *
            static_cast<std::size_t>(smatchet::whisper::WindowsAudioCapture::kCaptureSampleRate);
        if (shapedPcm.size() > maxSamples) {
            LOG_WARN("Whisper: clip exceeded WhisperMaxClipSec=%d (had %zu samples, capping to %zu)",
                     cfg.WhisperMaxClipSec, shapedPcm.size(), maxSamples);
            shapedPcm = smatchet::whisper::pure::CapClipSamples(shapedPcm, maxSamples);
        }
    }
    if (shapedPcm.empty()) {
        outError = "audio buffer empty after trim (entire clip below silence threshold)";
        return false;
    }

    const std::string modelDir = ResolveWhisperModelDir();
    const bool localPresent =
        !cfg.WhisperModel.empty() && smatchet::whisper::catalog::IsModelPresent(cfg.WhisperModel, modelDir);
    const std::string requestedMode = cfg.WhisperMode.empty() ? std::string("auto") : cfg.WhisperMode;

    std::string effectiveMode;
    if (requestedMode == "cloud") {
        effectiveMode = "cloud";
    } else if (requestedMode == "local") {
        // "Local" is a promise that the recording stays on this machine: with no model installed
        // the request fails, it is never sent to the cloud endpoint in its place ("auto" does that).
        if (!localPresent) {
            outError = "local mode is selected but no speech model is installed; download a model in Preferences, "
                       "or choose another dictation mode";
            return false;
        }
        effectiveMode = "local";
    } else {
        effectiveMode = localPresent ? "local" : "cloud";
    }

    // Phase F — forward cfg.WhisperLanguage to whichever backend runs.
    // Default "en" matches the ggml-*.en models we ship; "auto" / empty
    // asks the backend to autodetect (only useful with a multilingual model
    // or against the cloud endpoint).
    const std::string langArg = cfg.WhisperLanguage.empty() ? std::string("en") : cfg.WhisperLanguage;

    if (effectiveMode == "local") {
        const std::string modelPath = modelDir + "/" + cfg.WhisperModel + ".bin";
        smatchet::whisper::WhisperLocal local;
        std::string loadErr;
        if (!local.LoadModel(modelPath, loadErr)) {
            outError = std::string("local model load failed: ") + loadErr;
            return false;
        }
        std::string err;
        if (!local.Transcribe(shapedPcm, langArg, stop, outText, err)) {
            outError = err;
            return false;
        }
        return true;
    }

    // Cloud path.
    const std::string apiKey = ResolveWhisperKeyFromConfig(cfg);
    if (apiKey.empty()) {
        outError = "no API key available - set WhisperApiKey or AiApiKey (provider=openai)";
        return false;
    }
    if (!smatchet::whisper::consent::CanCallCloudApi(cfg, apiKey)) {
        outError = "consent required: enable Whisper dictation in Preferences first";
        return false;
    }

    const std::vector<std::uint8_t> wavBytes =
        smatchet::whisper::pure::EncodeWav(shapedPcm, smatchet::whisper::WindowsAudioCapture::kCaptureSampleRate,
                                           smatchet::whisper::WindowsAudioCapture::kCaptureChannels);
    if (wavBytes.empty()) {
        outError = "WAV payload is empty (zero captured samples)";
        return false;
    }

    smatchet::whisper::WhisperApiClient client;
    return client.Transcribe(wavBytes, apiKey, langArg, stop, outText, outError);
}

namespace fb = smatchet::whisper::feedback;

// Repeated presses that fail the same way show one notice, not a stack of them.
constexpr std::int64_t kDictationFailureCooldownMs = 4000;

// When a notice of each kind last showed. UI thread only: read and written solely inside the
// closure PostDictationFailure posts.
std::int64_t g_dictationFailureLastShownMs[static_cast<int>(fb::DictationFailure::Count)] = {};

// Tells the user why a push-to-talk attempt typed nothing. Safe from any thread: the toast manager
// is UI-thread-only, so the notice is raised from a closure posted to the UI thread, and the
// closure holds nothing but the kind. The text is fixed; raw error text stays in the log.
void PostDictationFailure(AppController* app, fb::DictationFailure kind) {
    if (app == nullptr) {
        return;
    }
    app->PostToMainThread([kind]() {
        const int idx = static_cast<int>(kind);
        if (idx < 0 || idx >= static_cast<int>(fb::DictationFailure::Count)) {
            return;
        }
        const std::int64_t nowMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        // Under the mock seam every failure shows its notice: a scenario run must not depend on
        // whether a run moments before raised the same one.
        const bool cooldownApplies = !WhisperPlugin::MockTranscriptionActive();
        if (cooldownApplies &&
            !fb::FailureToastDue(g_dictationFailureLastShownMs[idx], nowMs, kDictationFailureCooldownMs)) {
            LOG_DEBUG("Whisper: failure notice kind=%d not repeated (shown moments ago)", idx);
            return;
        }
        g_dictationFailureLastShownMs[idx] = nowMs;
        const fb::DictationFailureCopy copy = fb::CopyFor(kind);
        const std::string title = SmatchetLocalization::T(copy.titleKey, copy.titleFallback);
        const std::string body = SmatchetLocalization::T(copy.bodyKey, copy.bodyFallback);
        SmatchetToastManager::Instance().Push(title, body, copy.warning ? ToastType::Warning : ToastType::Info,
                                              copy.warning ? 6000 : 3000);
    });
}

// Runs `task` on a background thread. False when no thread could be started: the caller then ends what the task was to
// end. Called from the hook thread too, where an exception would close the program.
bool TryLaunch(AppController* app, std::function<void()> task) {
    try {
        if (g_launchFailsForTests.load()) {
            throw std::runtime_error("refused by a test");
        }
        app->LaunchBackgroundTask(std::move(task));
        return true;
    } catch (const std::exception& e) {
        LOG_WARN("Whisper hotkey: could not start a background task: %s", e.what());
        return false;
    }
}

// The clip's audio cannot be transcribed because no thread could be started: takes back what the release announced.
void GiveUpTranscription(WhisperPlugin::PhaseEState* state, AppController* app) {
    state->transcribeInFlight.store(false, std::memory_order_release);
    g_dictationRouter.SetTranscribing(false);
    PostDictationFailure(app, fb::DictationFailure::Other);
}

// Hotkey-press path; the caller holds clipMutex. Starts capture if consent
// allows + nothing is in flight; mirrors the recording flag to the router so
// the UI indicator + overlay light up. NEVER touches ImGui state.
// True when a clip records now that did not before.
bool RunHotkeyPress_Worker(WhisperPlugin::PhaseEState* state, AppController* app) {
    // Mock-transcription seam — short-circuit before the consent + WASAPI
    // surface so headless scenario tests don't need a working mic or an
    // approved consent toggle. Only the recording flag flips (so the UI
    // indicator can still be exercised); the actual capture is skipped.
    if (WhisperPlugin::MockTranscriptionActive()) {
        bool expected = false;
        if (!state->captureActive.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            LOG_DEBUG("Whisper hotkey press ignored — capture already active (mock)");
            return false;
        }
        state->mockClip.store(true);
        g_dictationRouter.ClearDiscardRequest(); // a cancel left over from an earlier clip must not drop this one
        g_dictationRouter.SetRecording(true);
        LOG_DEBUG("Whisper hotkey: capture started (mock seam — WASAPI bypassed)");
        return true;
    }
    const TrackerConfig cfg = ConfigManager::Load();
    if (!smatchet::whisper::consent::CanCaptureMic(cfg)) {
        LOG_WARN(
            "Whisper hotkey: consent gate denied capture — Preferences > AI & Voice > Voice dictation not enabled");
        if (fb::ConsentOffNoticeDue(cfg.WhisperEnabled, smatchet::whisper::IsThisProcessForeground())) {
            PostDictationFailure(app, fb::DictationFailure::ConsentOff);
        }
        return false;
    }
    bool expected = false;
    if (!state->captureActive.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        LOG_DEBUG("Whisper hotkey press ignored — capture already active");
        return false;
    }
    state->mockClip.store(false);
    std::string capErr;
    if (!state->capture.Start(capErr)) {
        LOG_ERROR("Whisper hotkey: capture start failed: %s", capErr.c_str());
        state->captureActive.store(false, std::memory_order_release);
        PostDictationFailure(app, fb::DictationFailure::CaptureStartFailed);
        return false;
    }
    // SetRecording is lock-free atomic — safe from worker; UI thread polls it
    // every frame for the indicator + overlay.
    g_dictationRouter.ClearDiscardRequest(); // a cancel left over from an earlier clip must not drop this one
    g_dictationRouter.SetRecording(true);
    LOG_DEBUG("Whisper hotkey: capture started");
    return true;
}

// Hotkey-release path; the caller holds clipMutex. Stops capture, drains
// the PCM, runs transcription, and posts the resulting text into the
// focused InputText on the UI thread.
// Mock-transcription lower half of the release path — when the mock seam is
// armed, skip WASAPI drain entirely and queue the canned text for insertion
// after the configured delay. Split out of RunHotkeyRelease_Worker to keep both
// halves under the size cap. Production code never reaches this body (the caller
// gates on `mockClip`).
void RunHotkeyRelease_Mock_Worker(WhisperPlugin::PhaseEState* state, AppController* app, bool endedByUser) {
    bool wasActive = state->captureActive.exchange(false, std::memory_order_acq_rel);
    if (!wasActive) {
        LOG_DEBUG("Whisper hotkey release ignored — no active capture (mock)");
        return;
    }
    g_dictationRouter.SetRecording(false);
    if (g_dictationRouter.TakeDiscardRequest()) {
        LOG_INFO("Whisper hotkey (mock): clip cancelled on the overlay; nothing transcribed");
        return;
    }
    bool expectedFlight = false;
    if (!state->transcribeInFlight.compare_exchange_strong(expectedFlight, true, std::memory_order_acq_rel)) {
        LOG_DEBUG("Whisper hotkey release (mock): prior transcription still in flight");
        PostDictationFailure(app, fb::DictationFailure::Busy);
        return;
    }
    const WhisperPlugin::MockTranscription mock = WhisperPlugin::CurrentMockTranscription();
    WhisperPlugin::PhaseEState* localState = state;
    // Mirror the production indicator wire-up — the menu-bar "REC" → amber
    // "Transcribing..." switchover (SmatchetUI_MainMenu.cpp:492-499) keys
    // off this flag pair. Without it, the mock seam couldn't exercise cell 4
    // (Transcribing indicator) at all. Cleared inside the post-back on the
    // UI thread so the splice and indicator-clear land in the same frame,
    // matching the production semantics in RunHotkeyRelease_Worker.
    g_dictationRouter.SetTranscribing(true);
    const bool launched = TryLaunch(app, [app, localState, mock, endedByUser]() {
        // Simulate the wall-clock delay a real round-trip would incur so
        // the scenario observes the same press → asynchronous-post → insert
        // ordering as the production cloud / local path. Then hand off via
        // the same MainThreadDispatcher route the real release uses.
        smatchet::whisper::WaitUnlessStopped(mock.delay, [app]() { return app->IsShuttingDown(); });
        localState->transcribeInFlight.store(false, std::memory_order_release);
        const std::string text = mock.text;
        if (text.empty()) {
            // Same exit as a real clip that transcribes to nothing.
            g_dictationRouter.SetTranscribing(false);
            PostDictationFailure(app, fb::DictationFailure::NoSpeech);
            return;
        }
        app->PostCompletionToMainThread([text, endedByUser]() {
            SmatchetLocalizedImGui::InsertDictatedText(text);
            LOG_DEBUG("Whisper hotkey (mock): inserted %zu bytes of canned transcription", text.size());
            // Mirror production auto-send-on-punctuation gate — required for
            // scenario coverage of the AI Assistant hands-free chat round-trip.
            // Config is re-read here so the scenario can flip the pref between
            // press and release without restarting the plugin.
            const TrackerConfig cfgPost = ConfigManager::Load();
            if (g_dictationRouter.SendIfDictationEndedTheMessage(text,
                                                                 endedByUser && cfgPost.WhisperAutoSendOnPunctuation)) {
                LOG_DEBUG("Whisper hotkey (mock): auto-send on punctuation triggered for AI Assistant");
            }
            g_dictationRouter.SetTranscribing(false);
        });
    });
    if (!launched) {
        GiveUpTranscription(state, app);
    }
}

// `endedByUser` is false for a clip that ended without a key press. Its text is inserted but never sent on its own:
// nobody may be there to stop it.
void RunHotkeyRelease_Worker(WhisperPlugin::PhaseEState* state, AppController* app, bool endedByUser) {
    // Mock-transcription seam — for a clip started on it, skip WASAPI drain entirely and
    // queue the canned text for insertion after the configured delay. This is
    // the lower half of the test-injection contract exposed by
    // `WhisperPlugin::SetMockTranscription`. Production code never reaches
    // this branch.
    if (state->mockClip.load()) {
        RunHotkeyRelease_Mock_Worker(state, app, endedByUser);
        return;
    }

    // Only proceed if WE flipped the active flag — guards against a release
    // event for a press we never observed (rare; stuck-key recovery).
    bool wasActive = state->captureActive.exchange(false, std::memory_order_acq_rel);
    if (!wasActive) {
        LOG_DEBUG("Whisper hotkey release ignored — no active capture");
        return;
    }

    state->capture.Stop();
    std::vector<std::int16_t> pcm;
    state->capture.DrainCapturedPcm(pcm);
    g_dictationRouter.SetRecording(false);
    // Esc or Cancel on the recording overlay: the audio is dropped unheard, with no notice (the user asked).
    if (g_dictationRouter.TakeDiscardRequest()) {
        LOG_INFO("Whisper hotkey: clip cancelled on the overlay; %zu samples dropped, nothing transcribed", pcm.size());
        return;
    }

    if (pcm.empty()) {
        LOG_INFO("Whisper hotkey: 0 PCM samples captured (release within < 1 chunk)");
        PostDictationFailure(app, fb::DictationFailure::TooShort);
        return;
    }

    bool expectedFlight = false;
    if (!state->transcribeInFlight.compare_exchange_strong(expectedFlight, true, std::memory_order_acq_rel)) {
        LOG_DEBUG("Whisper hotkey release: prior transcription still in flight; dropping new audio");
        PostDictationFailure(app, fb::DictationFailure::Busy);
        return;
    }

    // Hand the actual transcription off to LaunchBackgroundTask so the hook
    // thread returns to the OS message pump quickly. Worker captures pcm by
    // value and `state` by raw pointer — state lives as long as the plugin,
    // and the app joins its workers before the plugin is destroyed.
    WhisperPlugin::PhaseEState* localState = state;
    std::vector<std::int16_t> pcmMove = std::move(pcm);
    // Tell the UI that a transcription is now in flight — the menu-bar +
    // overlay indicators flip from "REC" to "Transcribing..." until the
    // post-back below clears it. Cleared in every exit path (success,
    // failure, empty-text) so the indicator never gets stuck on.
    g_dictationRouter.SetTranscribing(true);
    const bool launched = TryLaunch(app, [app, localState, pcmMove, endedByUser]() {
        std::string text;
        std::string err;
        const bool ok = RunTranscriptionPipeline_Worker(pcmMove, [app]() { return app->IsShuttingDown(); }, text, err);
        // Clear the in-flight flag inside the worker so the next press can
        // start without waiting on the dispatcher drain.
        localState->transcribeInFlight.store(false, std::memory_order_release);
        if (!ok) {
            LOG_WARN("Whisper hotkey: transcription failed: %s", err.c_str());
            g_dictationRouter.SetTranscribing(false);
            PostDictationFailure(app, fb::ClassifyTranscriptionError(err));
            return;
        }
        if (text.empty()) {
            LOG_INFO("Whisper hotkey: transcription returned empty string (silence?)");
            g_dictationRouter.SetTranscribing(false);
            PostDictationFailure(app, fb::DictationFailure::NoSpeech);
            return;
        }
        // UI-thread hand-off — the router splices into the focused InputText.
        // Phase F — if the splice target is the AI Assistant chat input AND
        // the transcription ends with sentence-final punctuation AND the
        // cfg.WhisperAutoSendOnPunctuation toggle is on, fire the AI Assistant
        // Send action so hands-free chat round-trips work. Configuration is
        // re-read on the UI thread (cheap; ConfigManager has an in-memory
        // cache) to pick up any Preferences toggle that landed between the
        // hotkey press and the transcription completing.
        app->PostCompletionToMainThread([text, endedByUser]() {
            SmatchetLocalizedImGui::InsertDictatedText(text);
            LOG_DEBUG("Whisper hotkey: inserted %zu bytes of transcription", text.size());
            const TrackerConfig cfgPost = ConfigManager::Load();
            if (g_dictationRouter.SendIfDictationEndedTheMessage(text,
                                                                 endedByUser && cfgPost.WhisperAutoSendOnPunctuation)) {
                LOG_DEBUG("Whisper hotkey: auto-send on punctuation triggered for AI Assistant");
            }
            // Indicator cleared here on the success path so the user sees
            // the splice land + the indicator vanish in the same frame.
            g_dictationRouter.SetTranscribing(false);
        });
    });
    if (!launched) {
        GiveUpTranscription(state, app);
    }
}

// Ends the microphone and drops what it heard. The caller holds clipMutex.
void StopCaptureAndDropAudio(WhisperPlugin::PhaseEState* state) {
    if (state->captureActive.exchange(false, std::memory_order_acq_rel)) {
        state->capture.Stop();
        std::vector<std::int16_t> dropped;
        state->capture.DrainCapturedPcm(dropped);
    }
    g_dictationRouter.SetRecording(false);
}

std::int64_t SteadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Ends a clip that was cancelled or got too long, unless the next press already did. Background
// task: stopping the microphone takes longer than a frame.
void EndClip_Worker(WhisperPlugin::PhaseEState* state) {
    std::lock_guard<std::mutex> lock(state->clipMutex);
    AppController* const app = state->app;
    if (app != nullptr && state->tapLatch.TakeEnding()) {
        RunHotkeyRelease_Worker(state, app, /*endedByUser=*/false);
    }
}

// For a clip that is recording. False also when reading the settings throws: the microphone then goes off.
bool ConsentStillGiven() {
    try {
        return smatchet::whisper::consent::CanGoOnRecording(ConfigManager::Load());
    } catch (const std::exception& e) {
        LOG_WARN("Whisper hotkey: could not read the settings while recording: %s", e.what());
        return false;
    }
}

// The clip-length setting. When reading it throws, the shortest clip: the watch then ends on the consent check anyway.
int LongestClipSec() {
    try {
        return ConfigManager::Load().WhisperMaxClipSec;
    } catch (const std::exception& e) {
        LOG_WARN("Whisper hotkey: could not read the clip length: %s", e.what());
        return 1;
    }
}

// Voice dictation was switched off while `clip` records: ends it and drops the audio unheard.
void DropClip_Worker(WhisperPlugin::PhaseEState* state, std::uint64_t clip, int maxClipSec) {
    using smatchet::whisper::HotkeyTapLatch;
    std::lock_guard<std::mutex> lock(state->clipMutex);
    if (state->app == nullptr ||
        state->tapLatch.Watch(clip, SteadyNowMs(), maxClipSec) == HotkeyTapLatch::OnWatchDo::Done) {
        return; // it ended another way, and a clip that started since is not this one's to drop
    }
    LOG_INFO("Whisper hotkey: dictation was switched off; the clip is dropped");
    state->tapLatch.Cancel();
    state->tapLatch.TakeEnding(); // the capture is ended here
    StopCaptureAndDropAudio(state);
}

// Ends a clip that reaches the longest clip length, or whose consent is taken back, whether the key is held or a tap
// keeps it recording. Runs until the clip ended.
void WatchClip_Worker(AppController* app, WhisperPlugin::PhaseEState* state, std::uint64_t clip) {
    using smatchet::whisper::HotkeyTapLatch;
    const int maxClipSec = LongestClipSec();
    while (!app->IsShuttingDown()) {
        const HotkeyTapLatch::OnWatchDo todo = state->tapLatch.Watch(clip, SteadyNowMs(), maxClipSec);
        if (todo == HotkeyTapLatch::OnWatchDo::Stop) {
            LOG_INFO("Whisper hotkey: clip ended at the longest clip length (setting: %d s)", maxClipSec);
            EndClip_Worker(state);
            PostDictationFailure(app, fb::DictationFailure::ClipLimit);
        }
        if (todo != HotkeyTapLatch::OnWatchDo::Wait) {
            return;
        }
        if (!state->mockClip.load() && !ConsentStillGiven()) {
            DropClip_Worker(state, clip, maxClipSec);
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

// The hotkey went down: start a clip, or end the one a tap left recording. Hook or command thread.
void OnHotkeyDown(WhisperPlugin::PhaseEState* state) {
    using smatchet::whisper::HotkeyTapLatch;
    std::lock_guard<std::mutex> lock(state->clipMutex);
    AppController* const app = state->app;
    if (app == nullptr) {
        return;
    }
    if (state->tapLatch.Press() == HotkeyTapLatch::OnPressDo::Stop) {
        RunHotkeyRelease_Worker(state, app, /*endedByUser=*/true);
        return;
    }
    if (state->tapLatch.TakeEnding()) {
        // A cancelled or too long clip whose worker has not come round to it, or a held one whose key-up got lost.
        RunHotkeyRelease_Worker(state, app, /*endedByUser=*/false);
    }
    if (!RunHotkeyPress_Worker(state, app)) {
        return;
    }
    const std::uint64_t clip = state->tapLatch.Started(SteadyNowMs());
    if (state->tapLatch.TakeEnding()) {
        RunHotkeyRelease_Worker(state, app, /*endedByUser=*/false); // cancelled as soon as the overlay came up
        return;
    }
    // Held or tapped: the key-up can get lost (a lock screen, a remote session that drops), and the microphone would
    // stay on.
    if (!TryLaunch(app, [app, state, clip]() { WatchClip_Worker(app, state, clip); })) {
        state->tapLatch.Cancel();
        state->tapLatch.TakeEnding(); // the capture is ended here
        StopCaptureAndDropAudio(state);
        PostDictationFailure(app, fb::DictationFailure::Other);
    }
}

// The hotkey came up: end the clip, unless this was a tap that keeps recording. Hook or command thread.
void OnHotkeyUp(WhisperPlugin::PhaseEState* state) {
    using smatchet::whisper::HotkeyTapLatch;
    std::lock_guard<std::mutex> lock(state->clipMutex);
    AppController* const app = state->app;
    if (app == nullptr) {
        return;
    }
    const bool capturing = state->captureActive.load(std::memory_order_acquire) && g_dictationRouter.IsRecording();
    const std::int64_t releasedAtMs = SteadyNowMs(); // before the settings are read, which can take a moment
    const TrackerConfig cfg = ConfigManager::Load();
    const HotkeyTapLatch::OnReleaseDo todo = state->tapLatch.Release(releasedAtMs, cfg.WhisperTapToToggle, capturing);
    if (todo == HotkeyTapLatch::OnReleaseDo::KeepRecording) {
        g_dictationRouter.SetRecordingLatched(true);
    } else if (todo == HotkeyTapLatch::OnReleaseDo::Stop) {
        RunHotkeyRelease_Worker(state, app, /*endedByUser=*/true);
    }
}

smatchet::cmd::Command BuildSimulatePressCommand(WhisperPlugin::PhaseEState* state) {
    using smatchet::cmd::Command;
    using smatchet::cmd::CommandContext;
    using smatchet::cmd::CommandResult;
    using smatchet::cmd::ErrorCode;

    Command c;
    c.Name = "whisper.simulate-press";
    c.DeveloperOnly = true;
    c.Category = "whisper";
    c.Summary = "Simulate a hotkey press for bucket-E testing (no hardware key required).";
    c.Description = "Test-helper that triggers the Phase E onPress callback directly. Does not require the "
                    "configured hotkey to be physically depressed. Pair with `whisper.simulate-release` to "
                    "exercise the full capture + transcribe + insert path without a real mic hold. A second press "
                    "in a row ends the clip and starts a new one, except while a tap keeps recording (the "
                    "tap-to-start-and-stop setting): then it only ends the clip, as the key does.";
    c.Destructive = false;
    c.Idempotent = false;
    c.AsyncSafe = true;
    c.DryRunSupported = false;
    c.Handler = [state](const nlohmann::json& /*args*/, const CommandContext& ctx) -> CommandResult {
        // CPP_CODE_AUDIT.md #15: this is registered AsyncSafe=true in the global command
        // registry and starts real WASAPI mic capture with no hotkey press or visible
        // prompt — reachable from the loopback MCP surface, so a local MCP client could
        // silently trigger the mic. It's a bucket-E test helper (CI drives it via CLI
        // --spawn); block MCP clients and scripts rather than every non-UI source, so
        // CLI-driven CI keeps working.
        if (smatchet::cmd::IsRemoteControl(ctx)) {
            return CommandResult::Failure(ErrorCode::ValidationError,
                                          "whisper.simulate-press is not available to MCP clients or scripts.");
        }
        if (state == nullptr) {
            return CommandResult::Success(nlohmann::json{{"started", false}, {"error", "Phase E state unavailable"}});
        }
        OnHotkeyDown(state);
        nlohmann::json out;
        out["started"] = state->captureActive.load(std::memory_order_acquire);
        return CommandResult::Success(std::move(out));
    };
    return c;
}

smatchet::cmd::Command BuildSimulateReleaseCommand(WhisperPlugin::PhaseEState* state) {
    using smatchet::cmd::Command;
    using smatchet::cmd::CommandContext;
    using smatchet::cmd::CommandResult;

    Command c;
    c.Name = "whisper.simulate-release";
    c.DeveloperOnly = true;
    c.Category = "whisper";
    c.Summary = "Simulate a hotkey release for bucket-E testing.";
    c.Description = "Test-helper that triggers the Phase E onRelease callback directly. Drains any PCM "
                    "captured since the matching `whisper.simulate-press` and runs the transcription + "
                    "insertion pipeline. Without a real mic, the captured PCM is empty and the pipeline "
                    "logs `0 PCM samples captured` then returns cleanly — useful for exercising the wire-up "
                    "without an audio device.";
    c.Destructive = false;
    c.Idempotent = true;
    c.AsyncSafe = true;
    c.DryRunSupported = false;
    c.Handler = [state](const nlohmann::json& /*args*/, const CommandContext& ctx) -> CommandResult {
        // Like whisper.simulate-press: it could keep a clip recording that the user holds, or end it.
        if (smatchet::cmd::IsRemoteControl(ctx)) {
            return CommandResult::Failure(smatchet::cmd::ErrorCode::ValidationError,
                                          "whisper.simulate-release is not available to MCP clients or scripts.");
        }
        if (state == nullptr) {
            return CommandResult::Success(nlohmann::json{{"released", false}, {"error", "Phase E state unavailable"}});
        }
        OnHotkeyUp(state);
        nlohmann::json out;
        out["released"] = true;
        return CommandResult::Success(std::move(out));
    };
    return c;
}

} // namespace

// Phase F — process-wide singleton accessor. Set inside OnStart, cleared
// inside OnStop. The Preferences UI uses this to call ReregisterHotkey
// without threading the plugin pointer through AppController. Mutating two
// callers race-free is not a concern: OnStart / OnStop run on the main
// thread, and ReregisterHotkey is invoked from the UI thread Preferences
// callback — strictly sequenced.
namespace {
WhisperPlugin* g_whisperPluginInstance = nullptr;
} // namespace

WhisperPlugin* WhisperPlugin::InstanceForUi() { return g_whisperPluginInstance; }

WhisperPlugin::WhisperPlugin() : phaseE_(std::make_unique<PhaseEState>()) {}
WhisperPlugin::~WhisperPlugin() = default;

void* WhisperPlugin::QueryCapability(PluginCapabilityId id) {
    // static_cast to the capability base first: under multiple inheritance a void* taken from
    // `this` would point at the IPlugin subobject.
    if (id == PluginCapabilityId::MainWindowBanner) {
        return static_cast<IPluginMainWindowBanner*>(this);
    }
    if (id == PluginCapabilityId::PreferencesPage) {
        return static_cast<IPluginPreferencesPage*>(this);
    }
    return nullptr;
}

void WhisperPlugin::DrawPreferencesPage(IAppThreading& app, UiDrawSession& d) {
    smatchet::whisper::prefs::DrawPage(*this, app, d);
}

bool WhisperPlugin::DrawMainWindowBanner(IAppThreading& app, TrackerConfig& cfg) {
    // The plugin owns the visibility test: once the user has answered, nothing draws.
    if (cfg.WhisperSetupCompleted) {
        return false;
    }
    SMATCHET_UI_PERF_SCOPE("SmatchetWhisperSetupBanner::Render");
    return smatchet::whisper::banner::Render(app, cfg);
}

bool WhisperPlugin::ReregisterHotkey(const std::string& descriptor, std::string& outError) {
    outError.clear();
    if (!phaseE_) {
        outError = "WhisperPlugin not started yet";
        return false;
    }
    smatchet::whisper::hotkey::Hotkey hk;
    std::string parseErr;
    if (!smatchet::whisper::hotkey::Parse(descriptor, hk, parseErr)) {
        outError = std::string("parse: ") + parseErr;
        return false;
    }
    // Tear down the existing hook before installing the new one — the Win32
    // global-hotkey hook owns a thread + message pump, so re-Register-ing
    // without Unregister-ing first leaks the prior thread and leaves the
    // stale combo firing. Unregister is idempotent.
    phaseE_->hotkey.Unregister();
    PhaseEState* state = phaseE_.get();
    std::string regErr;
    const bool ok =
        phaseE_->hotkey.Register(hk, [state]() { OnHotkeyDown(state); }, [state]() { OnHotkeyUp(state); }, regErr);
    if (!ok) {
        outError = std::string("register: ") + regErr;
        LOG_WARN("WhisperPlugin::ReregisterHotkey: failed to re-install hotkey '%s': %s", descriptor.c_str(),
                 regErr.c_str());
        return false;
    }
    LOG_INFO("WhisperPlugin::ReregisterHotkey: hotkey re-registered as '%s'", descriptor.c_str());
    return true;
}

void WhisperPlugin::OnStart(AppController& app) {
    if (!phaseE_) {
        phaseE_ = std::make_unique<PhaseEState>();
    }
    {
        std::lock_guard<std::mutex> lock(phaseE_->clipMutex);
        phaseE_->app = &app;
    }
    g_whisperPluginInstance = this;

    // Esc or Cancel on the overlay ends the capture at once: a tap has no key release to wait for, and a held key's
    // can get lost.
    PhaseEState* const discardState = phaseE_.get();
    g_dictationRouter.SetDiscardCallback([discardState]() {
        AppController* const owner = discardState->app; // UI thread, the one that writes it: no lock, no wait
        if (!discardState->tapLatch.Cancel() || owner == nullptr) {
            return;
        }
        if (!TryLaunch(owner, [discardState]() { EndClip_Worker(discardState); })) {
            EndClip_Worker(discardState); // a short stall, but the microphone does not stay on
        }
    });

    if (!phaseE_->commandsRegistered) {
        phaseE_->commandsRegistered = true;
        smatchet::cmd::CommandRegistry& reg = app.Commands();
        reg.Register(BuildStatusCommand(phaseE_.get()));
        reg.Register(BuildTranscribeOnceCommand());
        reg.Register(BuildDownloadModelCommand());
        reg.Register(BuildModelProgressCommand());
        reg.Register(BuildCancelDownloadCommand());
        reg.Register(BuildSimulatePressCommand(phaseE_.get()));
        reg.Register(BuildSimulateReleaseCommand(phaseE_.get()));
    }

    // Phase E — install the push-to-talk hotkey. Parse failure / register
    // failure both leave the plugin running so the CLI / palette flow still
    // works; only the hardware-key path is lost.
    const TrackerConfig cfg = ConfigManager::Load();
    smatchet::whisper::hotkey::Hotkey hk;
    std::string parseErr;
    if (smatchet::whisper::hotkey::Parse(cfg.WhisperHotkey, hk, parseErr)) {
        PhaseEState* state = phaseE_.get();
        std::string regErr;
        const bool ok = phaseE_->hotkey.Register(
            hk,
            [state]() {
                // Hook thread — must not touch ImGui. Worker routines below
                // are pure C++ / WASAPI; UI updates are routed via the
                // dictation router atomic flag (polled on the UI thread).
                OnHotkeyDown(state);
            },
            [state]() { OnHotkeyUp(state); }, regErr);
        if (!ok) {
            LOG_WARN("WhisperPlugin: global hotkey '%s' registration failed: %s — push-to-talk "
                     "disabled (CLI / palette commands still work)",
                     cfg.WhisperHotkey.c_str(), regErr.c_str());
        } else {
            LOG_INFO("WhisperPlugin: global hotkey '%s' registered.", cfg.WhisperHotkey.c_str());
        }
    } else {
        LOG_WARN("WhisperPlugin: hotkey descriptor '%s' failed to parse: %s — push-to-talk disabled",
                 cfg.WhisperHotkey.c_str(), parseErr.c_str());
    }

    LOG_INFO("WhisperPlugin: Phase E started; whisper.{status,transcribe-once,download-model,"
             "model-progress,cancel-download,simulate-press,simulate-release} registered "
             "(local backend %s).",
             smatchet::whisper::WhisperLocal::BackendBuildState());
}

void WhisperPlugin::OnStop() {
    // The app joins the download's thread after this, with no time limit: a model still on its way would
    // keep the closing window on screen until the last byte. The partial file stays, so the next download
    // of that model resumes.
    PluginOwnedDownloader().Cancel();
    smatchet::whisper::banner::BannerOwnedDownloader().Cancel();
    if (phaseE_) {
        // Tear down the hotkey FIRST — the hook thread must stop before the
        // capture instance is destroyed, otherwise a late hook fire could
        // touch a half-destructed WindowsAudioCapture.
        phaseE_->hotkey.Unregister();
        g_dictationRouter.SetDiscardCallback(nullptr);
        // Not before the hook thread is joined: it takes this mutex. A worker that is ending a clip finishes first,
        // with the app still there; one that comes later finds none.
        std::lock_guard<std::mutex> lock(phaseE_->clipMutex);
        phaseE_->tapLatch.Cancel();
        phaseE_->tapLatch.TakeEnding(); // the capture is ended here
        // Drain any active capture so the router's recording flag clears
        // before SmatchetUI's last frame.
        StopCaptureAndDropAudio(phaseE_.get());
        // Clear the in-flight transcription indicator too. If a release worker
        // is mid-pipeline when the plugin tears down (shutdown / hot-reload),
        // its post-back will never run; the menu bar would otherwise stay on
        // the amber "Transcribing..." label forever.
        g_dictationRouter.SetTranscribing(false);
        phaseE_->app = nullptr;
    }
    if (g_whisperPluginInstance == this) {
        g_whisperPluginInstance = nullptr;
    }
    LOG_INFO("WhisperPlugin: stopped.");
}
