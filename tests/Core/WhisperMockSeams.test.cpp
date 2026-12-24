#include <doctest/doctest.h>

#include "WhisperApiClient.h"
#include "WhisperStopCheck.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

using smatchet::whisper::WhisperApiClient;

TEST_CASE("WhisperApiClient: mock-response seam is initially inactive") {
    WhisperApiClient::ClearMockResponse();
    CHECK_FALSE(WhisperApiClient::MockResponseActive());
}

TEST_CASE("WhisperApiClient: SetMockResponse activates the seam") {
    WhisperApiClient::ClearMockResponse();
    WhisperApiClient::SetMockResponse("hello world");
    CHECK(WhisperApiClient::MockResponseActive());
    WhisperApiClient::ClearMockResponse();
    CHECK_FALSE(WhisperApiClient::MockResponseActive());
}

TEST_CASE("WhisperApiClient: SetMockResponse with empty string still activates") {
    WhisperApiClient::ClearMockResponse();
    WhisperApiClient::SetMockResponse("");
    CHECK(WhisperApiClient::MockResponseActive());
    WhisperApiClient::ClearMockResponse();
    CHECK_FALSE(WhisperApiClient::MockResponseActive());
}

TEST_CASE("WhisperApiClient: ClearMockResponse is idempotent") {
    WhisperApiClient::ClearMockResponse();
    WhisperApiClient::ClearMockResponse();
    WhisperApiClient::ClearMockResponse();
    CHECK_FALSE(WhisperApiClient::MockResponseActive());
}

TEST_CASE("WhisperApiClient: SetMockResponse re-activates after clear") {
    WhisperApiClient::ClearMockResponse();
    WhisperApiClient::SetMockResponse("first");
    CHECK(WhisperApiClient::MockResponseActive());
    WhisperApiClient::ClearMockResponse();
    CHECK_FALSE(WhisperApiClient::MockResponseActive());
    WhisperApiClient::SetMockResponse("second");
    CHECK(WhisperApiClient::MockResponseActive());
    WhisperApiClient::ClearMockResponse();
}

TEST_CASE("WhisperApiClient: SetMockResponse overwrites existing mock") {
    WhisperApiClient::ClearMockResponse();
    WhisperApiClient::SetMockResponse("first");
    WhisperApiClient::SetMockResponse("second");
    CHECK(WhisperApiClient::MockResponseActive());
    WhisperApiClient::ClearMockResponse();
}

// #3124: the shutdown joins the workers that wait and transcribe, so both end soon after the stop is asked for.
TEST_CASE("WaitUnlessStopped: ends early on a stop and waits the whole time without one") {
    using smatchet::whisper::WaitUnlessStopped;
    using Clock = std::chrono::steady_clock;

    int asked = 0;
    const Clock::time_point start = Clock::now();
    CHECK_FALSE(WaitUnlessStopped(std::chrono::seconds(60), [&asked]() { return ++asked > 2; }));
    CHECK(Clock::now() - start < std::chrono::seconds(10));
    CHECK(asked == 3);

    const Clock::time_point whole = Clock::now();
    CHECK(WaitUnlessStopped(std::chrono::milliseconds(120), []() { return false; }));
    CHECK(Clock::now() - whole >= std::chrono::milliseconds(120));
    CHECK(WaitUnlessStopped(std::chrono::milliseconds(1), smatchet::whisper::StopCheck()));
}

TEST_CASE("WhisperApiClient: a stopped transcription sends no request") {
    WhisperApiClient::ClearMockResponse();
    WhisperApiClient client;
    const std::vector<std::uint8_t> wav(64, 0);
    std::string text = "before";
    std::string error;
    CHECK_FALSE(client.Transcribe(wav, "unused-key", "en", text, error, []() { return true; }));
    CHECK(text.empty());
    CHECK(error == "stopped");
}
