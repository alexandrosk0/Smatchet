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

// First: httplib needs <winsock2.h> before the <windows.h> that ghc/filesystem includes.
#include <httplib.h>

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
#include <thread>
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

// ---- Cancelling (GitHub Issue #3312): closing the app joins the download's thread with no time limit, so
// WhisperPlugin::OnStop cancels it first and the worker must stop quickly.

TEST_CASE("ModelDownloader: a cancel before the worker runs sends no request and creates no file") {
    RecordingThreading threading;
    FreshDestDir dest;
    ModelDownloader dl;
    std::string err;

    REQUIRE(dl.Start(threading, ConsentedConfig(), kModelId, dest.Str(), err));
    dl.Cancel();
    REQUIRE(threading.tasks.size() == 1);
    threading.tasks[0]();
    CHECK(dl.GetProgress().state == ModelDownloader::State::Cancelled);
    CHECK_FALSE(dl.IsRunning());
    std::error_code ec;
    CHECK_FALSE(fs::exists(dest.Str() + "/" + kModelId + ".bin.partial", ec));

    // The cancel was for that download only: the next one starts with a clear flag.
    CHECK(dl.Start(threading, ConsentedConfig(), kModelId, dest.Str(), err));
    CHECK(dl.IsRunning());
}

namespace {

bool AllowLoopback(const std::string& url) { return url.compare(0, 17, "http://127.0.0.1:") == 0; }

// A loopback HTTP server for one test; stopped and joined on scope exit.
class LoopbackServer {
  public:
    LoopbackServer() : port_(server.bind_to_any_port("127.0.0.1")) {}
    ~LoopbackServer() {
        server.stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }
    LoopbackServer(const LoopbackServer&) = delete;
    LoopbackServer& operator=(const LoopbackServer&) = delete;
    void Run() {
        thread_ = std::thread([this] { server.listen_after_bind(); });
        server.wait_until_ready();
    }
    std::string Url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/model.bin"; }

    httplib::Server server;

  private:
    int port_;
    std::thread thread_;
};

} // namespace

TEST_CASE("FetchModelToPartial: a cancel stops a transfer that sends nothing more") {
    std::atomic<bool> release{false};
    LoopbackServer srv;
    srv.server.Get("/model.bin", [&release](const httplib::Request&, httplib::Response& res) {
        res.set_content_provider(1000000, "application/octet-stream",
                                 [&release](std::size_t offset, std::size_t, httplib::DataSink& sink) {
                                     if (offset == 0) {
                                         return sink.write("abcd", 4);
                                     }
                                     // Stalls inside one call: returning without a write would end the reply.
                                     while (!release.load()) {
                                         std::this_thread::sleep_for(std::chrono::milliseconds(10));
                                     }
                                     return false;
                                 });
    });
    srv.Run();
    FreshDestDir dest;
    std::error_code ec;
    fs::create_directories(dest.Str(), ec);
    const std::string partial = dest.Str() + "/m.partial";

    std::atomic<bool> cancel{false};
    std::atomic<std::uint64_t> got{0};
    smatchet::whisper::detail::ModelFetchResult result;
    std::thread worker([&] {
        result = smatchet::whisper::detail::FetchModelToPartial(srv.Url(), partial, "m", &AllowLoopback, cancel,
                                                                [&got](std::uint64_t total) { got.store(total); });
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (got.load() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto cancelledAt = std::chrono::steady_clock::now();
    cancel.store(true);
    worker.join();
    const auto took = std::chrono::steady_clock::now() - cancelledAt;
    release.store(true);

    CHECK(result.cancelled);
    CHECK(result.bytesWritten == 4u);
    CHECK(took < std::chrono::seconds(5));   // the low-speed floor would take 30 s
    CHECK(fs::file_size(partial, ec) == 4u); // kept for the next start
}

TEST_CASE("FetchModelToPartial: the partial file never keeps the server's error page") {
    int status = 0;
    std::uint64_t before = 10; // bytes already on disk
    bool error = false;
    SUBCASE("416: every byte is already on disk, so it goes on to verification") { status = 416; }
    SUBCASE("503: a failure") {
        status = 503;
        error = true;
    }
    SUBCASE("300, which has a page but no address to follow: a failure") {
        status = 300;
        error = true;
    }
    SUBCASE("503 on a first download: the next one starts at byte 0") {
        status = 503;
        error = true;
        before = 0;
    }
    LoopbackServer srv;
    srv.server.Get("/model.bin", [status](const httplib::Request&, httplib::Response& res) {
        res.status = status;
        res.set_content("<html>error page</html>", "text/html");
    });
    srv.Run();
    FreshDestDir dest;
    std::error_code ec;
    fs::create_directories(dest.Str(), ec);
    const std::string partial = dest.Str() + "/m.partial";
    if (before > 0) {
        std::ofstream(partial, std::ios::binary) << "0123456789";
    }

    const std::atomic<bool> cancel{false};
    const smatchet::whisper::detail::ModelFetchResult result = smatchet::whisper::detail::FetchModelToPartial(
        srv.Url(), partial, "m", &AllowLoopback, cancel, [](std::uint64_t) {});
    CHECK_FALSE(result.cancelled);
    CHECK(result.error.empty() != error);
    CHECK(result.bytesWritten == before);
    CHECK(fs::file_size(partial, ec) == before);
}

TEST_CASE("FetchModelToPartial: a server that ignores the resume offset sends the file from its start (#3121)") {
    const std::string whole = "the whole file";
    int status = 0;
    SUBCASE("200 with the whole file: the bytes on disk are replaced") { status = 200; }
    SUBCASE("206 with the rest: it is added to them") { status = 206; }
    LoopbackServer srv;
    srv.server.Get("/model.bin", [&](const httplib::Request& req, httplib::Response& res) {
        CHECK(req.get_header_value("Range") == "bytes=4-");
        res.status = status; // httplib cuts the body to the requested range only for a 206
        res.set_content(whole, "application/octet-stream");
    });
    srv.Run();
    FreshDestDir dest;
    std::error_code ec;
    fs::create_directories(dest.Str(), ec);
    const std::string partial = dest.Str() + "/m.partial";
    std::ofstream(partial, std::ios::binary) << "the ";

    const std::atomic<bool> cancel{false};
    std::uint64_t shown = 0;
    const smatchet::whisper::detail::ModelFetchResult result = smatchet::whisper::detail::FetchModelToPartial(
        srv.Url(), partial, "m", &AllowLoopback, cancel, [&shown](std::uint64_t total) { shown = total; });
    CHECK(result.error == "");
    std::ifstream in(partial, std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) == whole);
    CHECK(result.bytesWritten == whole.size());
    CHECK(shown == whole.size());
}

TEST_CASE("FetchModelToPartial: a host that does not answer is an error and keeps the partial file") {
    FreshDestDir dest;
    std::error_code ec;
    fs::create_directories(dest.Str(), ec);
    const std::string partial = dest.Str() + "/m.partial";
    std::ofstream(partial, std::ios::binary) << "0123";
    std::string url;
    {
        const LoopbackServer closed; // its port is free again after this block
        url = closed.Url();
    }
    const std::atomic<bool> cancel{false};
    const smatchet::whisper::detail::ModelFetchResult result =
        smatchet::whisper::detail::FetchModelToPartial(url, partial, "m", &AllowLoopback, cancel, [](std::uint64_t) {});
    CHECK_FALSE(result.cancelled);
    CHECK_FALSE(result.error.empty());
    CHECK(fs::file_size(partial, ec) == 4u);
}

#if defined(SMATCHET_WHISPER_SRC_DIR)
namespace {
std::string ReadWholeFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
} // namespace

TEST_CASE("WhisperPlugin::OnStop cancels both downloaders before anything else (GitHub Issue #3312)") {
    const std::string src = ReadWholeFile(std::string(SMATCHET_WHISPER_SRC_DIR) + "/WhisperPlugin.cpp");
    const std::size_t begin = src.find("void WhisperPlugin::OnStop() {");
    REQUIRE(begin != std::string::npos);
    const std::size_t rest = src.find("if (phaseE_)", begin);
    REQUIRE(rest != std::string::npos);
    const std::string head = src.substr(begin, rest - begin);
    CHECK(head.find("PluginOwnedDownloader().Cancel();") != std::string::npos);
    CHECK(head.find("BannerOwnedDownloader().Cancel();") != std::string::npos);
}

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
