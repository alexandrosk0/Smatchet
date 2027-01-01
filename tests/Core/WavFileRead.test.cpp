#include "../../Source/Plugins/Whisper/WavFileRead.h"

#include "NonAsciiFolder.h"

#include <doctest/doctest.h>

TEST_CASE("ReadWavFile: a recording in a non-ASCII folder is read, an empty or missing one is reported") {
    const NonAsciiFolder folder;
    const ghc::filesystem::path wav = folder.Path() / "take.wav";
    { ghc::filesystem::ofstream(wav, std::ios::binary) << "RIFF"; }
    std::vector<std::uint8_t> bytes;
    std::string error;
    REQUIRE(ReadWavFile(wav.u8string(), bytes, error));
    CHECK(std::string(bytes.begin(), bytes.end()) == "RIFF");

    { ghc::filesystem::ofstream(wav, std::ios::binary | std::ios::trunc); }
    CHECK_FALSE(ReadWavFile(wav.u8string(), bytes, error));
    CHECK(error.find("empty") != std::string::npos);
    CHECK_FALSE(ReadWavFile((folder.Path() / "none.wav").u8string(), bytes, error));
    CHECK(error.find("not found") != std::string::npos);
}
