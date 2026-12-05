// ModelPresenceCache (debt 2026-11-29-whisper-model-presence-stat-every-frame). The Preferences page
// must read a cached presence snapshot instead of statting the model files on every frame, and the
// stats must run on a background task. The tests drive the cache with a fake IAppThreading that queues
// background tasks and main-thread posts (so each step is explicit), an injected clock, and an injected
// probe: no filesystem, no threads, no sleeps.
//
// The last test is a source guard: DrawWhisperModelPicker must not call the raw IsModelPresent stat.

#include <doctest/doctest.h>

#if defined(SMATCHET_WITH_WHISPER)

#include "Commands/IAppThreading.h"
#include "ModelPresenceCache.h"

#include <chrono>
#include <cstddef>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using smatchet::whisper::ModelDownloader;
using smatchet::whisper::ModelPresenceCache;

// Queues work so a test decides when the background task and the main-thread post run.
class QueuedThreading final : public IAppThreading {
  public:
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { posts.push_back(std::move(fn)); }
    void LaunchBackgroundTask(std::function<void()> task) override {
        if (throwOnLaunch) {
            throw std::runtime_error("launcher refused");
        }
        if (dropTasks) {
            return; // destroyed unrun, as at shutdown
        }
        tasks.push_back(std::move(task));
    }
    bool throwOnLaunch = false;
    bool dropTasks = false;

    // Runs every queued background task (which queues its posts), then every post. Returns tasks run.
    std::size_t Drain() {
        std::vector<std::function<void()>> t;
        t.swap(tasks);
        for (std::size_t i = 0; i < t.size(); ++i) {
            t[i]();
        }
        std::vector<std::function<void()>> p;
        p.swap(posts);
        for (std::size_t i = 0; i < p.size(); ++i) {
            p[i]();
        }
        return t.size();
    }

    std::vector<std::function<void()>> tasks;
    std::vector<std::function<void()>> posts;
};

// A fake "disk": which ids exist, and how many probes ran.
struct FakeDisk {
    std::map<std::string, bool> files;
    int probes = 0;
    bool throws = false;
    std::string lastDir;
};

struct Rig {
    FakeDisk disk;
    ModelPresenceCache::Clock::time_point t{};
    QueuedThreading app;
    std::vector<std::string> catalog{"ggml-tiny.en", "ggml-base.en"};
    ModelDownloader::State dl = ModelDownloader::State::Idle;
    std::string dir = "dir-a";
    std::string selected = "ggml-base.en";
    ModelPresenceCache cache;

    Rig()
        : cache(
              [this](const std::string& id, const std::string& d) {
                  ++disk.probes;
                  disk.lastDir = d;
                  if (disk.throws) {
                      throw std::runtime_error("unreadable directory");
                  }
                  const std::map<std::string, bool>::const_iterator it = disk.files.find(id);
                  return it != disk.files.end() && it->second;
              },
              std::chrono::seconds(2), [this]() { return t; }) {}

    void Poll() { cache.Poll(app, dir, selected, catalog, dl); }
    void Advance(std::chrono::milliseconds ms) { t += ms; }
};

} // namespace

TEST_CASE("ModelPresenceCache: first Poll reads nothing synchronously and the draw sees 'absent, unsettled'") {
    Rig r;
    r.disk.files["ggml-base.en"] = true;
    r.Poll();
    CHECK(r.disk.probes == 0); // the stat belongs to the background task
    CHECK(r.app.tasks.size() == 1);
    CHECK_FALSE(r.cache.IsPresent("ggml-base.en"));
    CHECK_FALSE(r.cache.IsSettled());

    r.app.Drain();
    CHECK(r.cache.IsSettled());
    CHECK(r.cache.IsPresent("ggml-base.en"));
    CHECK_FALSE(r.cache.IsPresent("ggml-tiny.en"));
    CHECK(r.disk.lastDir == "dir-a");
}

TEST_CASE("ModelPresenceCache: steady-state frames within the TTL do no work") {
    Rig r;
    r.Poll();
    r.app.Drain();
    const int probesAfterLoad = r.disk.probes;
    for (int frame = 0; frame < 100; ++frame) {
        r.Advance(std::chrono::milliseconds(16));
        r.Poll();
    }
    CHECK(r.app.tasks.empty());
    CHECK(r.disk.probes == probesAfterLoad);
}

TEST_CASE("ModelPresenceCache: TTL expiry re-probes in the background and picks up an external delete") {
    Rig r;
    r.disk.files["ggml-base.en"] = true;
    r.Poll();
    r.app.Drain();
    REQUIRE(r.cache.IsPresent("ggml-base.en"));

    r.disk.files["ggml-base.en"] = false; // deleted outside the app
    r.Advance(std::chrono::milliseconds(1999));
    r.Poll();
    CHECK(r.app.tasks.empty()); // not yet due
    CHECK(r.cache.IsPresent("ggml-base.en"));

    r.Advance(std::chrono::milliseconds(1));
    r.Poll();
    REQUIRE(r.app.tasks.size() == 1);
    CHECK(r.cache.IsSettled()); // a TTL refresh does not unsettle the snapshot (no button flicker)
    r.app.Drain();
    CHECK_FALSE(r.cache.IsPresent("ggml-base.en"));
}

TEST_CASE("ModelPresenceCache: a download completing flips the shown state without waiting for the TTL") {
    Rig r;
    r.Poll();
    r.app.Drain();
    REQUIRE_FALSE(r.cache.IsPresent("ggml-base.en"));

    r.dl = ModelDownloader::State::Downloading;
    r.Poll();
    r.app.Drain();
    r.disk.files["ggml-base.en"] = true; // rename onto the final path
    r.dl = ModelDownloader::State::Complete;
    r.Poll(); // same millisecond: no TTL has elapsed
    CHECK_FALSE(r.cache.IsSettled());
    r.app.Drain();
    CHECK(r.cache.IsSettled());
    CHECK(r.cache.IsPresent("ggml-base.en"));
}

TEST_CASE("ModelPresenceCache: Failed and Cancelled transitions also refresh") {
    for (ModelDownloader::State terminal : {ModelDownloader::State::Failed, ModelDownloader::State::Cancelled}) {
        Rig r;
        r.Poll();
        r.app.Drain();
        r.dl = ModelDownloader::State::Downloading;
        r.Poll();
        r.app.Drain();
        const int before = r.disk.probes;
        r.dl = terminal;
        r.Poll();
        CHECK(r.app.Drain() == 1);
        CHECK(r.disk.probes > before);
    }
}

TEST_CASE("ModelPresenceCache: a directory change drops the old answers and refreshes") {
    Rig r;
    r.disk.files["ggml-base.en"] = true;
    r.Poll();
    r.app.Drain();
    REQUIRE(r.cache.IsPresent("ggml-base.en"));

    r.dir = "dir-b";
    r.Poll();
    CHECK_FALSE(r.cache.IsPresent("ggml-base.en")); // never show another directory's answer
    CHECK_FALSE(r.cache.IsSettled());
    r.app.Drain();
    CHECK(r.disk.lastDir == "dir-b");
    CHECK(r.cache.IsSettled());
}

TEST_CASE("ModelPresenceCache: selecting a non-catalog model probes it too") {
    Rig r;
    r.selected = "custom-model";
    r.disk.files["custom-model"] = true;
    r.Poll();
    r.app.Drain();
    CHECK(r.cache.IsPresent("custom-model"));

    r.selected = "ggml-tiny.en"; // a catalog id: no duplicate probe, but the selection change refreshes
    r.Poll();
    CHECK_FALSE(r.cache.IsSettled());
    r.app.Drain();
    CHECK(r.cache.IsSettled());
    CHECK_FALSE(r.cache.IsPresent("custom-model"));
}

TEST_CASE("ModelPresenceCache: only one refresh is in flight at a time") {
    Rig r;
    r.Poll();
    r.Poll();
    r.Advance(std::chrono::seconds(10));
    r.Poll();
    CHECK(r.app.tasks.size() == 1);
    r.app.Drain();
}

TEST_CASE("ModelPresenceCache: a refresh launched before an invalidation cannot overwrite the snapshot") {
    Rig r;
    r.Poll(); // refresh #1 launched, not yet run
    REQUIRE(r.app.tasks.size() == 1);
    r.disk.files["ggml-base.en"] = true;
    r.cache.Invalidate();
    r.app.Drain(); // result #1 arrives after the invalidation
    CHECK_FALSE(r.cache.IsSettled());
    CHECK_FALSE(r.cache.IsPresent("ggml-base.en")); // discarded

    r.Poll(); // relaunch
    REQUIRE(r.app.tasks.size() == 1);
    r.app.Drain();
    CHECK(r.cache.IsSettled());
    CHECK(r.cache.IsPresent("ggml-base.en"));
}

TEST_CASE("ModelPresenceCache: a task dropped unrun releases the in-flight latch") {
    Rig r;
    r.app.dropTasks = true;
    r.Poll();
    CHECK(r.app.tasks.empty());
    r.app.dropTasks = false;
    r.Poll(); // inside the back-off: a dropping launcher is not hammered every frame
    CHECK(r.app.tasks.empty());
    r.Advance(std::chrono::seconds(2));
    r.Poll(); // not wedged: the claim released the latch when the closure died
    CHECK(r.app.tasks.size() == 1);
    r.app.Drain();
    CHECK(r.cache.IsSettled());
}

TEST_CASE("ModelPresenceCache: a throwing launcher is contained and retried only after a back-off") {
    Rig r;
    r.app.throwOnLaunch = true;
    CHECK_NOTHROW(r.Poll());
    CHECK_FALSE(r.cache.IsSettled());
    r.app.throwOnLaunch = false;
    r.Poll(); // inside the back-off window: no relaunch yet
    CHECK(r.app.tasks.empty());
    r.Advance(std::chrono::seconds(2));
    r.Poll();
    CHECK(r.app.tasks.size() == 1);
    r.app.Drain();
    CHECK(r.cache.IsSettled());
}

TEST_CASE("ModelPresenceCache: a post dropped unrun releases the latch") {
    Rig r;
    r.Poll();
    REQUIRE(r.app.tasks.size() == 1);
    r.app.tasks[0]();
    r.app.tasks.clear();
    r.app.posts.clear(); // the posted closure is destroyed unrun
    r.Poll();
    CHECK(r.app.tasks.size() == 1); // not wedged
    r.app.Drain();
    CHECK(r.cache.IsSettled());
}

TEST_CASE("ModelPresenceCache: a page closed for longer than the TTL unsettles without dropping labels") {
    Rig r;
    r.disk.files["ggml-base.en"] = true;
    r.Poll();
    r.app.Drain();
    REQUIRE(r.cache.IsSettled());

    r.Advance(std::chrono::seconds(60)); // page closed; no Poll calls, no state transition seen
    r.disk.files["ggml-base.en"] = false;
    r.Poll();
    CHECK_FALSE(r.cache.IsSettled());         // Download stays held
    CHECK(r.cache.IsPresent("ggml-base.en")); // old label kept: no flicker
    r.app.Drain();
    CHECK(r.cache.IsSettled());
    CHECK_FALSE(r.cache.IsPresent("ggml-base.en"));
}

TEST_CASE("ModelPresenceCache: IsKnown covers probed ids and the empty id only") {
    Rig r;
    CHECK(r.cache.IsKnown(""));
    CHECK_FALSE(r.cache.IsKnown("custom-model"));
    r.selected = "custom-model";
    r.Poll();
    r.app.Drain();
    CHECK(r.cache.IsKnown("custom-model"));
    CHECK(r.cache.IsKnown("ggml-tiny.en"));
}

TEST_CASE("ModelPresenceCache: an unreadable directory (throwing probe) reads as absent and does not wedge") {
    Rig r;
    r.disk.throws = true;
    r.Poll();
    CHECK_NOTHROW(r.app.Drain());
    CHECK(r.cache.IsSettled());
    CHECK_FALSE(r.cache.IsPresent("ggml-base.en"));

    r.disk.throws = false;
    r.disk.files["ggml-base.en"] = true;
    r.Advance(std::chrono::seconds(2));
    r.Poll();
    r.app.Drain();
    CHECK(r.cache.IsPresent("ggml-base.en"));
}

TEST_CASE("ModelPresenceCache: a result posted after the cache is destroyed is harmless") {
    QueuedThreading app;
    {
        ModelPresenceCache cache([](const std::string&, const std::string&) { return true; }, std::chrono::seconds(2));
        const std::vector<std::string> catalog{"ggml-tiny.en"};
        cache.Poll(app, "d", "ggml-tiny.en", catalog, ModelDownloader::State::Idle);
    }
    CHECK_NOTHROW(app.Drain());
}

TEST_CASE("ModelPresenceCache: an empty probe reports everything absent") {
    QueuedThreading app;
    ModelPresenceCache cache(ModelPresenceCache::ProbeFn(), std::chrono::seconds(2));
    const std::vector<std::string> catalog{"ggml-tiny.en"};
    cache.Poll(app, "d", "ggml-tiny.en", catalog, ModelDownloader::State::Idle);
    app.Drain();
    CHECK(cache.IsSettled());
    CHECK_FALSE(cache.IsPresent("ggml-tiny.en"));
}

#if defined(SMATCHET_WHISPER_SRC_DIR)
namespace {
std::string ReadWholeFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
} // namespace

TEST_CASE("the Preferences model picker draw path no longer stats the model files (Pillar 2)") {
    const std::string src = ReadWholeFile(std::string(SMATCHET_WHISPER_SRC_DIR) + "/WhisperPreferencesPage.cpp");
    REQUIRE_FALSE(src.empty());
    const std::string begin = "void DrawWhisperModelPicker(";
    const std::size_t start = src.find(begin);
    REQUIRE(start != std::string::npos);
    const std::size_t end = src.find("\n}\n", start); // first column-0 closing brace ends the function
    REQUIRE(end != std::string::npos);
    const std::string body = src.substr(start, end - start);
    CHECK(body.find("IsModelPresent") == std::string::npos);
    CHECK(body.find("ghc::filesystem") == std::string::npos);
    CHECK(body.find("presence.Poll(") != std::string::npos); // reads the cache instead
}
#endif

#endif // SMATCHET_WITH_WHISPER
