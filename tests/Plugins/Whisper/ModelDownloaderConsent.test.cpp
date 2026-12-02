// ModelDownloader::Start consent gate (GitHub Issue #2577). Start decides consent from the
// TrackerConfig the caller passes in, never from the disk copy, so the two UI download buttons need no
// synchronous ConfigManager::Save/Load on the UI thread. The tests drive Start with a fake
// IAppThreading that records the dispatched task and never runs it: no network, no worker thread, no
// config file. The only filesystem access is the destination directory under the system temp dir.
//
// The last test is a source guard: the two button TUs must stay free of ConfigManager::Save/Load, so
// a re-introduced synchronous config round trip on the UI thread fails the suite.

#include <doctest/doctest.h>

#if defined(SMATCHET_WITH_WHISPER)

#include "Commands/IAppThreading.h"
#include "ConfigManager.h"
#include "ModelDownloader.h"
#include "WhisperConsentGate.h"

#include <ghc/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace fs = ghc::filesystem;
using smatchet::whisper::ModelDownloader;
namespace consent = smatchet::whisper::consent;

constexpr const char* kModelId = "ggml-tiny.en"; // a catalog id (ModelCatalog.cpp)

// Records the background task instead of running it; the worker (cpr) never starts.
class RecordingThreading final : public IAppThreading {
  public:
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()>) override {}
    void LaunchBackgroundTask(std::function<void()> task) override { tasks.push_back(std::move(task)); }
    std::vector<std::function<void()>> tasks;
};

// A unique, not-yet-existing destination under the temp dir; removed on scope exit.
class FreshDestDir {
  public:
    FreshDestDir() {
        static std::atomic<unsigned> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        std::error_code ec;
        path_ = fs::temp_directory_path(ec) /
                ("smatchet_dl_consent_" + std::to_string(stamp) + "_" + std::to_string(counter.fetch_add(1)));
    }
    ~FreshDestDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    FreshDestDir(const FreshDestDir&) = delete;
    FreshDestDir& operator=(const FreshDestDir&) = delete;
    std::string Str() const { return path_.string(); }
    bool Exists() const {
        std::error_code ec;
        return fs::exists(path_, ec);
    }

  private:
    fs::path path_;
};

TrackerConfig ConsentedConfig() {
    TrackerConfig cfg;
    cfg.WhisperEnabled = true;
    cfg.WhisperConsentTimestampSec = consent::NowEpochSec();
    return cfg;
}

} // namespace

TEST_CASE("ModelDownloader::Start accepts fresh consent carried by the passed config") {
    RecordingThreading threading;
    FreshDestDir dest;
    ModelDownloader dl;
    std::string err = "stale";

    CHECK(dl.Start(threading, ConsentedConfig(), kModelId, dest.Str(), err));
    CHECK(err.empty());
    CHECK(threading.tasks.size() == 1);
    CHECK(dest.Exists());
    CHECK(dl.IsRunning());
    CHECK(dl.GetProgress().modelId == kModelId);
}

TEST_CASE("ModelDownloader::Start refuses without consent and touches nothing on disk") {
    RecordingThreading threading;
    FreshDestDir dest;
    ModelDownloader dl;
    std::string err;

    SUBCASE("no consent timestamp") {
        TrackerConfig cfg = ConsentedConfig();
        cfg.WhisperConsentTimestampSec = 0;
        CHECK_FALSE(dl.Start(threading, cfg, kModelId, dest.Str(), err));
    }
    SUBCASE("stale consent timestamp (older than the 30 s window)") {
        TrackerConfig cfg = ConsentedConfig();
        cfg.WhisperConsentTimestampSec = consent::NowEpochSec() - 3600;
        CHECK_FALSE(dl.Start(threading, cfg, kModelId, dest.Str(), err));
    }
    SUBCASE("dictation disabled") {
        TrackerConfig cfg = ConsentedConfig();
        cfg.WhisperEnabled = false;
        CHECK_FALSE(dl.Start(threading, cfg, kModelId, dest.Str(), err));
    }

    CHECK(err.find("consent required") != std::string::npos);
    CHECK(threading.tasks.empty());
    CHECK_FALSE(dest.Exists()); // the gate runs before any directory is created
    CHECK_FALSE(dl.IsRunning());
    CHECK(dl.GetProgress().state == ModelDownloader::State::Idle);
}

TEST_CASE("ModelDownloader::Start reads only the passed config: a later change to it does not matter") {
    RecordingThreading threading;
    FreshDestDir dest;
    ModelDownloader dl;
    std::string err;

    TrackerConfig cfg = ConsentedConfig();
    CHECK(dl.Start(threading, cfg, kModelId, dest.Str(), err));
    cfg.WhisperEnabled = false; // Start keeps no reference to cfg
    cfg.WhisperConsentTimestampSec = 0;
    CHECK(dl.IsRunning());
    CHECK(threading.tasks.size() == 1);
}

TEST_CASE("ModelDownloader::Start still validates the model id and a running fetch before consent") {
    RecordingThreading threading;
    FreshDestDir dest;
    ModelDownloader dl;
    std::string err;

    CHECK_FALSE(dl.Start(threading, ConsentedConfig(), "", dest.Str(), err));
    CHECK(err == "model id is empty");
    CHECK_FALSE(dl.Start(threading, ConsentedConfig(), "no-such-model", dest.Str(), err));
    CHECK(err.find("unknown model id") != std::string::npos);

    CHECK(dl.Start(threading, ConsentedConfig(), kModelId, dest.Str(), err));
    CHECK_FALSE(dl.Start(threading, ConsentedConfig(), kModelId, dest.Str(), err));
    CHECK(err == "model download is already running");
    CHECK(threading.tasks.size() == 1);
}

TEST_CASE("ModelDownloader::Start rejects an empty destination after consent passes") {
    RecordingThreading threading;
    ModelDownloader dl;
    std::string err;

    CHECK_FALSE(dl.Start(threading, ConsentedConfig(), kModelId, "", err));
    CHECK(err == "model destination directory is empty");
    CHECK(threading.tasks.empty());
    CHECK_FALSE(dl.IsRunning());
}

#if defined(SMATCHET_WHISPER_SRC_DIR)
namespace {
std::string ReadWholeFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
} // namespace

TEST_CASE("the two Download buttons stay free of synchronous config I/O (Pillar 2)") {
    const std::string dir = SMATCHET_WHISPER_SRC_DIR;
    for (const char* file : {"WhisperSetupBanner.cpp", "WhisperPreferencesPage.cpp"}) {
        CAPTURE(file);
        const std::string src = ReadWholeFile(dir + "/" + file);
        REQUIRE_FALSE(src.empty());
        CHECK(src.find("ConfigManager::Save") == std::string::npos);
        CHECK(src.find("ConfigManager::Load") == std::string::npos);
    }
}
#endif

#endif // SMATCHET_WITH_WHISPER
