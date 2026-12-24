// Folder names with letters outside ASCII, from the environment to the files the app starts with (#3029, #3079): the
// growing read behind the wide Win32 calls, the storage-mode marker, the default imgui.ini, and a start whose shared
// folder name is not UTF-8. The Win32 cases run in SmatchetTests on Windows; everything else runs on every platform.

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "FileIo.h"
#include "Logger.h"
#include "SizedReadPure.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace {

using smatchet::fileio::kSizedReadFirstChars;
using smatchet::fileio::kSizedReadMaxChars;

/// Like GetEnvironmentVariableW: a value that does not fit reports the size it needs, terminator included.
std::string ReadLikeEnvironment(const std::string& value, int& calls) {
    return smatchet::fileio::ReadSized<char>([&](char* buffer, std::size_t capacity) -> std::size_t {
        ++calls;
        if (value.size() >= capacity) {
            return value.size() + 1;
        }
        std::copy(value.begin(), value.end(), buffer);
        return value.size();
    });
}

/// Like GetModuleFileNameW: a value that does not fit is cut and reports the capacity.
std::string ReadLikeModulePath(const std::string& value) {
    return smatchet::fileio::ReadSized<char>([&](char* buffer, std::size_t capacity) -> std::size_t {
        const std::size_t n = std::min(value.size(), capacity);
        std::copy(value.begin(), value.begin() + static_cast<std::ptrdiff_t>(n), buffer);
        return n;
    });
}

const char* const kFolder = "\xC3\x89t\xC3\xA9 \xE6\x97\xA5"; // "Été 日" as UTF-8

} // namespace

TEST_CASE("ReadSized grows to the whole value and never returns a cut one (#3029)") {
    int calls = 0;
    CHECK(ReadLikeEnvironment("", calls).empty());
    CHECK(ReadLikeEnvironment("C:/Users/x", calls) == "C:/Users/x");
    for (const std::size_t size : {kSizedReadFirstChars - 1, kSizedReadFirstChars, kSizedReadFirstChars + 1,
                                   std::size_t{5000}, kSizedReadMaxChars - 1}) {
        CAPTURE(size);
        const std::string value(size, 'p');
        calls = 0;
        CHECK(ReadLikeEnvironment(value, calls) == value);
        CHECK(calls <= 2); // the size it reports is enough
        CHECK(ReadLikeModulePath(value) == value);
    }
    CHECK(ReadLikeEnvironment(std::string(kSizedReadMaxChars, 'p'), calls).empty());
    CHECK(ReadLikeModulePath(std::string(kSizedReadMaxChars + 10, 'p')).empty());
}

TEST_CASE("the storage choice is read back from a folder with letters outside ASCII (#3079)") {
    smatchet_tests::TestEnvGuard env;
    using Pref = ConfigManager::StoragePreference;
    const std::string dir = ConfigManager::GetUserDataDirectory() + kFolder + "/";
    CHECK(ConfigManager::GetStoragePreference(dir, Pref::Shared) == Pref::Shared); // no marker yet
    REQUIRE(static_cast<bool>(ConfigManager::SetStoragePreference(dir, Pref::Portable)));
    CHECK(ghc::filesystem::exists(ghc::filesystem::u8path(ConfigManager::GetStoragePreferenceFlagPath(dir))));
    CHECK(ConfigManager::GetStoragePreference(dir, Pref::Shared) == Pref::Portable);
    REQUIRE(static_cast<bool>(ConfigManager::SetStoragePreference(dir, Pref::Shared)));
    CHECK(ConfigManager::GetStoragePreference(dir, Pref::Portable) == Pref::Shared);
#if !defined(_WIN32)
    struct stat st {};
    const mode_t mask = ::umask(022);
    REQUIRE(static_cast<bool>(ConfigManager::SetStoragePreference(dir, Pref::Portable)));
    ::umask(mask);
    REQUIRE(::stat(ConfigManager::GetStoragePreferenceFlagPath(dir).c_str(), &st) == 0);
    CHECK((st.st_mode & S_IROTH) != 0); // a shared install's other users read it too
#endif
}

TEST_CASE("the first start in a folder with letters outside ASCII saves its layout and its settings (#3029)") {
    smatchet_tests::TestEnvGuard env;
    const std::string dir = ConfigManager::GetUserDataDirectory() + kFolder + "/";
    ConfigManager::SetUserDataDirectory(dir);
    ConfigManager::InvalidateCache();
    ConfigManager::PrepareImGuiSettingsForBoot();
    CHECK(ghc::filesystem::exists(ghc::filesystem::u8path(ConfigManager::GetImGuiSettingsPath())));

    TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.LayoutSchemaVersion == +ConfigManager::kCurrentLayoutSchemaVersion); // +: CHECK would odr-use it
    cfg.MaxUserChanges = 77;
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().MaxUserChanges == 77);
}

TEST_CASE("a start whose settings cannot be saved still starts and reports it (#3029)") {
    smatchet_tests::TestEnvGuard env;
    (void)ConfigManager::TakeConfigWriteFailureNotice();
    {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.LayoutSchemaVersion = 0;
        ConfigManager::Save(cfg);
    }
    // A folder where the config file should be: the write fails on every platform.
    ghc::filesystem::remove(ConfigManager::GetConfigPath());
    ghc::filesystem::create_directory(ConfigManager::GetConfigPath());
    ConfigManager::InvalidateCache();
    CHECK_NOTHROW(ConfigManager::PrepareImGuiSettingsForBoot());
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
}

#if defined(_WIN32)
TEST_CASE("EnvironmentUtf8 and ModulePathUtf8 answer in UTF-8 on Windows (#3029)") {
    const std::wstring wide = L"C:\\Users\\Jos\u00e9\\" + std::wstring(400, L'\u65e5');
    REQUIRE(::SetEnvironmentVariableW(L"SMATCHET_TEST_WIDE_ENV", wide.c_str()) != 0);
    CHECK(smatchet::fileio::EnvironmentUtf8("SMATCHET_TEST_WIDE_ENV") == smatchet::fileio::WideToUtf8(wide));
    ::SetEnvironmentVariableW(L"SMATCHET_TEST_WIDE_ENV", nullptr);
    CHECK(smatchet::fileio::EnvironmentUtf8("SMATCHET_TEST_WIDE_ENV").empty());
    CHECK(smatchet::fileio::Utf8ToWide(smatchet::fileio::WideToUtf8(wide)) == wide);
    CHECK(smatchet::fileio::WideToUtf8(std::wstring(1, static_cast<wchar_t>(0xD800))) == "\xEF\xBF\xBD");
    CHECK_FALSE(smatchet::fileio::ModulePathUtf8().empty());
}
#else
TEST_CASE("a shared folder whose name is not UTF-8 does not stop the start or the saves (#3029)") {
    smatchet_tests::TestEnvGuard env;
    const std::string before = smatchet::fileio::EnvironmentUtf8("XDG_CONFIG_HOME");
    REQUIRE(::setenv("XDG_CONFIG_HOME", "/home/jos\xE9/.config", 1) == 0);
    ConfigManager::InvalidateCache();
    ConfigManager::PrepareImGuiSettingsForBoot();
    TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.LayoutSchemaVersion == +ConfigManager::kCurrentLayoutSchemaVersion); // +: CHECK would odr-use it
    cfg.MaxUserChanges = 78;
    CHECK_NOTHROW(ConfigManager::Save(cfg));
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().MaxUserChanges == 78);
    if (before.empty()) {
        ::unsetenv("XDG_CONFIG_HOME");
    } else {
        ::setenv("XDG_CONFIG_HOME", before.c_str(), 1);
    }
    ConfigManager::InvalidateCache();
}
#endif

TEST_CASE("the log file is made in a folder with letters outside ASCII (#3029)") {
    smatchet_tests::TestEnvGuard env;
    const std::string dir = ConfigManager::GetUserDataDirectory() + "/" + kFolder;
    REQUIRE(ghc::filesystem::create_directories(ghc::filesystem::u8path(dir)));
    const std::string file = dir + "/log.txt";
    Logger::Instance().SetFileSinkPath(file);
    LOG_WARN("boot paths: a line for the file");
    Logger::Instance().FlushFileSink();
    Logger::Instance().SetFileSinkPath(""); // joins the writer, so the file is closed
    REQUIRE(ghc::filesystem::exists(ghc::filesystem::u8path(file)));
    CHECK(ghc::filesystem::file_size(ghc::filesystem::u8path(file)) > 0u);
}
