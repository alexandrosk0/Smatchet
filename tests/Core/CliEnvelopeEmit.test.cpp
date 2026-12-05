// CliEnvelopeEmit.test.cpp — EmitEnvelope must hand the envelope to the OS before it returns
// (Source/Standalone/CliEnvelope.cpp). A caller that captures `cmd ... 2>&1` through a pipe makes
// stdout fully buffered; an envelope left in that buffer reaches the pipe only at process exit and
// is lost if the process dies in teardown first. The Bucket-E lane read exactly that as "no
// envelope" and retried a fully passing attempt.
//
// The tests point stdout at a temporary file (fully buffered, like a pipe), call EmitEnvelope and
// read the file back BEFORE any flush or close of our own: only the emitter's own flush can make
// the bytes visible there.

#include "CliCommandRunner_Internal.h"

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <io.h>
#define SMATCHET_TEST_DUP _dup
#define SMATCHET_TEST_DUP2 _dup2
#define SMATCHET_TEST_CLOSE _close
#define SMATCHET_TEST_FILENO _fileno
#else
#include <unistd.h>
#define SMATCHET_TEST_DUP dup
#define SMATCHET_TEST_DUP2 dup2
#define SMATCHET_TEST_CLOSE close
#define SMATCHET_TEST_FILENO fileno
#endif

namespace {

namespace fs = ghc::filesystem;

/// Redirects stdout into a fully buffered temporary file. Finish() reads what has reached the file
/// so far (no flush of our own) and then restores stdout, so every doctest assertion runs against
/// the returned string with the console reporter pointing at the real stdout again; a failing CHECK
/// is therefore printed, not swallowed by the capture file. The destructor restores too.
class StdoutToFile {
  public:
    StdoutToFile() {
        std::fflush(stdout);
        fd_ = SMATCHET_TEST_FILENO(stdout);
        saved_ = SMATCHET_TEST_DUP(fd_);
        std::error_code ec;
        // A unique name per capture: concurrently running rig processes must not share the file.
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ =
            (fs::temp_directory_path(ec) / ("smatchet-cli-envelope-emit-" + std::to_string(stamp) + ".txt")).string();
        // Binary mode so MSVC does not widen "\n" to "\r\n" and the byte comparisons hold. freopen
        // starts a fresh stream, so the setvbuf that follows is the first operation on it.
        redirected_ = saved_ >= 0 && std::freopen(path_.c_str(), "wb", stdout) != nullptr;
        active_ = redirected_ && std::setvbuf(stdout, nullptr, _IOFBF, 1 << 16) == 0;
        if (!active_)
            Restore(); // so the REQUIRE(Active()) that follows can report on the real stdout
    }
    ~StdoutToFile() {
        Restore();
        if (saved_ >= 0)
            SMATCHET_TEST_CLOSE(saved_);
        std::error_code ec;
        fs::remove(path_, ec);
    }
    StdoutToFile(const StdoutToFile&) = delete;
    StdoutToFile& operator=(const StdoutToFile&) = delete;

    bool Active() const { return active_; }

    /// What reached the file before any flush of ours, then stdout is restored.
    std::string Finish() {
        std::ifstream in(path_, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        Restore();
        return content;
    }

  private:
    // Keyed off "freopen was attempted and took effect", not off every step having succeeded.
    void Restore() {
        if (!redirected_ || restored_)
            return;
        restored_ = true;
        std::fflush(stdout);
        SMATCHET_TEST_DUP2(saved_, fd_);
    }

    int fd_ = -1;
    int saved_ = -1;
    bool redirected_ = false;
    bool active_ = false;
    bool restored_ = false;
    std::string path_;
};

nlohmann::json UiTestEnvelope() {
    nlohmann::json env;
    env["ok"] = true;
    env["command"] = "ui_test.run";
    env["data"] = {{"passed", 396}, {"failed", 0}};
    return env;
}

} // namespace

using smatchet::cli::detail::EmitEnvelope;

TEST_CASE("test rig: a plain fprintf to the redirected stdout stays buffered") {
    // Guards the other tests against vacuity: if stdout were line- or un-buffered here, "visible
    // right after EmitEnvelope" would hold without any flush in the emitter.
    StdoutToFile capture;
    REQUIRE(capture.Active());
    std::fprintf(stdout, "pending\n");
    const std::string got = capture.Finish();
    CHECK(got.empty());
}

TEST_CASE("EmitEnvelope flushes the full envelope before returning") {
    StdoutToFile capture;
    REQUIRE(capture.Active());
    const nlohmann::json env = UiTestEnvelope();
    EmitEnvelope(env, /*pretty=*/false, /*quiet=*/false);
    const std::string got = capture.Finish();
    CHECK(got == env.dump() + "\n");
}

TEST_CASE("EmitEnvelope flushes the pretty envelope before returning") {
    StdoutToFile capture;
    REQUIRE(capture.Active());
    const nlohmann::json env = UiTestEnvelope();
    EmitEnvelope(env, /*pretty=*/true, /*quiet=*/false);
    const std::string got = capture.Finish();
    CHECK(got == env.dump(2) + "\n");
}

TEST_CASE("EmitEnvelope flushes quiet-mode output before returning") {
    SUBCASE("items") {
        StdoutToFile capture;
        REQUIRE(capture.Active());
        nlohmann::json env;
        env["ok"] = true;
        env["data"] = {{"items", {"alpha", {{"id", "beta"}}}}};
        EmitEnvelope(env, false, /*quiet=*/true);
        const std::string got = capture.Finish();
        CHECK(got == "alpha\nbeta\n");
    }
    SUBCASE("object data") {
        StdoutToFile capture;
        REQUIRE(capture.Active());
        nlohmann::json env;
        env["ok"] = true;
        env["data"] = {{"passed", 3}};
        EmitEnvelope(env, false, true);
        const std::string got = capture.Finish();
        CHECK(got == "{\"passed\":3}\n");
    }
}

TEST_CASE("EmitEnvelope writes nothing for a failed envelope in quiet mode") {
    StdoutToFile capture;
    REQUIRE(capture.Active());
    nlohmann::json env;
    env["ok"] = false;
    EmitEnvelope(env, false, true);
    const std::string got = capture.Finish();
    CHECK(got.empty());
}
