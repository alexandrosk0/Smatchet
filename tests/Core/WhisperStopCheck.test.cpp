// A closing app ends a dictation worker early: its wait and its request (WhisperStopCheck.h, #3124).

#include <doctest/doctest.h>

#include "AiHttpFixture.h"
#include "WhisperApiClient.h"
#include "WhisperStopCheck.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace smatchet {
namespace whisper {
struct WhisperApiClientTestAccess {
    static bool TranscribeAt(const std::string& url, const std::vector<std::uint8_t>& wav, const std::string& key,
                             const std::string& language, const StopCheck& stop, std::string& text,
                             std::string& error) {
        return WhisperApiClient::TranscribeAt(url, wav, key, language, stop, text, error);
    }
};
} // namespace whisper
} // namespace smatchet

using smatchet::whisper::StopCheck;
using smatchet::whisper::WaitUnlessStopped;
using smatchet::whisper::WhisperApiClient;
using Clock = std::chrono::steady_clock;

TEST_CASE("WaitUnlessStopped: waits the whole time, or ends soon after the stop") {
    const Clock::time_point start = Clock::now();
    CHECK(WaitUnlessStopped(std::chrono::milliseconds(120), StopCheck()));
    CHECK(Clock::now() - start >= std::chrono::milliseconds(120));

    CHECK_FALSE(WaitUnlessStopped(std::chrono::milliseconds(0), [] { return true; }));

    std::atomic<bool> closing{false};
    std::thread closer([&closing] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        closing.store(true);
    });
    const Clock::time_point waitStart = Clock::now();
    const bool wholeWait = WaitUnlessStopped(std::chrono::seconds(30), [&closing] { return closing.load(); });
    const Clock::duration waited = Clock::now() - waitStart;
    closer.join();
    CHECK_FALSE(wholeWait);
    CHECK(waited < std::chrono::seconds(10));
}

TEST_CASE("WhisperApiClient: a request nobody waits for any more is not sent") {
    WhisperApiClient::ClearMockResponse();
    smatchet_tests::AiHttpFixture server;
    server.ScriptError(401, "{}");
    const std::vector<std::uint8_t> wav(64, 1);
    std::string text;
    std::string error;
    CHECK_FALSE(smatchet::whisper::WhisperApiClientTestAccess::TranscribeAt(
        server.BaseUrl() + "/v1/chat/completions", wav, "key", "en", [] { return true; }, text, error));
    CHECK(error == smatchet::whisper::kStoppedError);
    CHECK(server.RequestCount() == 0);

    // The same through the call the product makes, which hands the check on.
    CHECK_FALSE(WhisperApiClient().Transcribe(wav, "key", "en", [] { return true; }, text, error));
    CHECK(error == smatchet::whisper::kStoppedError);
}

TEST_CASE("WhisperApiClient: a server that stays silent does not hold up a closing app") {
    WhisperApiClient::ClearMockResponse();
    smatchet_tests::AiHttpFixture server;
    server.ScriptSilence(30000);
    const std::vector<std::uint8_t> wav(64, 1);
    std::string text;
    std::string error;
    const Clock::time_point start = Clock::now();
    const bool ok = smatchet::whisper::WhisperApiClientTestAccess::TranscribeAt(
        server.BaseUrl() + "/v1/chat/completions", wav, "key", "en", [&server] { return server.RequestCount() > 0; },
        text, error);
    CHECK_FALSE(ok);
    CHECK(error == smatchet::whisper::kStoppedError);
    CHECK(server.RequestCount() == 1);
    CHECK(Clock::now() - start < std::chrono::seconds(15));
}

#if defined(SMATCHET_WHISPER_SRC_DIR)
namespace {
// The body of the function that starts with `head`, up to the first closing brace in column 0.
std::string FunctionBody(const char* file, const std::string& head) {
    std::ifstream in(std::string(SMATCHET_WHISPER_SRC_DIR) + "/" + file, std::ios::binary);
    const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::size_t start = src.find("\n" + head);
    const std::size_t end = start == std::string::npos ? start : src.find("\n}", start);
    return end == std::string::npos ? std::string() : src.substr(start, end - start);
}

bool Has(const std::string& body, const char* text) { return body.find(text) != std::string::npos; }
} // namespace

// The app that closes cannot be had in a test here, so these pin that each worker is given its check.
TEST_CASE("every dictation worker that waits or sends is told when the app closes (#3124)") {
    const std::string release = FunctionBody("WhisperPlugin.cpp", "void RunHotkeyRelease_Worker(");
    CHECK(Has(release, "RunTranscriptionPipeline_Worker("));
    CHECK(Has(release, "app->IsShuttingDown()"));

    const std::string mock = FunctionBody("WhisperPlugin.cpp", "void RunHotkeyRelease_Mock_Worker(");
    CHECK(Has(mock, "WaitUnlessStopped("));
    CHECK(Has(mock, "app->IsShuttingDown()"));

    const std::string pipeline = FunctionBody("WhisperPlugin.cpp", "bool RunTranscriptionPipeline_Worker(");
    CHECK(Has(pipeline, "local.Transcribe(shapedPcm, langArg, stop,"));
    CHECK(Has(pipeline, "client.Transcribe(wavBytes, apiKey, langArg, stop,"));

    const std::string connection = FunctionBody("WhisperPreferencesPage.cpp", "void DrawWhisperTestConnection(");
    CHECK(Has(connection, "StopWhenClosing(app)"));
    CHECK(Has(connection, "StopRequested(stop)"));
    CHECK(Has(connection, "writeCb, onProgress)"));
    CHECK(Has(connection, "cpr::Redirect{smatchet::ai::pure::kAiFollowRedirects, false}"));
}

TEST_CASE("the keyboard hook counts the pause before a repeat from when the press was handled") {
    const std::string hook = FunctionBody(
        "GlobalHotkey_Win32.cpp", "LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {");
    const std::size_t press = hook.find("impl->onPress();");
    const std::size_t reported = hook.find("impl->held.Reported(");
    REQUIRE(press != std::string::npos);
    REQUIRE(reported != std::string::npos);
    CHECK(press < reported);
}
#endif
