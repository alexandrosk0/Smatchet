#pragma once

#include <ghc/filesystem.hpp>

#include <cstddef>
#include <cstdint>
#include <ios>
#include <string>
#include <system_error>
#include <vector>

// Read a WAV file (`path` in UTF-8) from disk into a byte buffer. No format validation — the
// caller (WhisperApiClient) trusts the multipart content-type and Whisper's
// server-side decoder. Returns false on stat failure / read truncation.
inline bool ReadWavFile(const std::string& path, std::vector<std::uint8_t>& out, std::string& outError) {
    std::error_code ec;
    if (!ghc::filesystem::exists(path, ec)) {
        outError = "WAV file not found: " + path;
        return false;
    }
    /* PILLAR2_WORKER_ONLY */ // est-latency: ~100ms — sole call site is whisper.transcribe-once handler (AsyncSafe =
                              // true, CLI worker thread).
    ghc::filesystem::ifstream f(ghc::filesystem::path(path), std::ios::binary);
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
