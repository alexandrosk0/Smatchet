#pragma once

#include <ghc/filesystem.hpp>

#include <chrono>
#include <string>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

inline unsigned long OwnProcessId() {
#ifdef _WIN32
    return static_cast<unsigned long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long>(getpid());
#endif
}

/// A folder no single Windows code page can name (o-umlaut, Cyrillic and Japanese). Removed on destruction.
class NonAsciiFolder {
  public:
    NonAsciiFolder() {
        static int counter = 0;
        path_ = ghc::filesystem::temp_directory_path() /
                ghc::filesystem::path("smatchet-J\xC3\xB6rg \xD0\x96 \xE6\x97\xA5-" + std::to_string(OwnProcessId()) +
                                      "-" + std::to_string(++counter));
        ghc::filesystem::create_directories(path_);
    }
    ~NonAsciiFolder() {
        for (int attempt = 0; attempt < 40; ++attempt) { // Windows may hold a program for a moment after it ended
            std::error_code ec;
            ghc::filesystem::remove_all(path_, ec);
            if (!ec) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    NonAsciiFolder(const NonAsciiFolder&) = delete;
    NonAsciiFolder& operator=(const NonAsciiFolder&) = delete;

    const ghc::filesystem::path& Path() const { return path_; }

  private:
    ghc::filesystem::path path_;
};
