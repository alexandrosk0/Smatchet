// Finding p4v / p4vc through the "App Paths" registry keys (P4vLaunch.cpp, RegisteredProgram). The registry is a
// private hive in a temporary file, so nothing is written to the user's own, and nothing is started: the program found
// is a batch file and the changelist holds `&`, which the launcher refuses. That refusal shows that the program was
// found.

#include "doctest/doctest.h"

#ifdef _WIN32

#include "Ui/P4vLaunch.h"

#include <ghc/filesystem.hpp>

#include <fstream>
#include <initializer_list>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

namespace fs = ghc::filesystem;

const wchar_t* const kProgram = L"smatchet-app-paths-probe"; // installed nowhere

// Stands for HKEY_CURRENT_USER and HKEY_LOCAL_MACHINE of this process while it lives.
class PrivateRegistry {
  public:
    explicit PrivateRegistry(const fs::path& file) : PrivateRegistry() { // so a failed REQUIRE runs the destructor
        const LSTATUS loaded = RegLoadAppKeyW(file.wstring().c_str(), &hive_, KEY_ALL_ACCESS, 0, 0);
        REQUIRE(loaded == ERROR_SUCCESS);
        user_ = Create(hive_, L"user");
        machine_ = Create(hive_, L"machine");
        REQUIRE(RegOverridePredefKey(HKEY_CURRENT_USER, user_) == ERROR_SUCCESS);
        REQUIRE(RegOverridePredefKey(HKEY_LOCAL_MACHINE, machine_) == ERROR_SUCCESS);
    }
    ~PrivateRegistry() {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr);
        for (const HKEY key : {user_, machine_, hive_}) {
            if (key != nullptr) {
                RegCloseKey(key);
            }
        }
    }
    PrivateRegistry(const PrivateRegistry&) = delete;
    PrivateRegistry& operator=(const PrivateRegistry&) = delete;

    void RegisterForUser(const std::wstring& value) { Register(user_, value); }
    void RegisterForMachine(const std::wstring& value) { Register(machine_, value); }

  private:
    PrivateRegistry() = default;

    static HKEY Create(HKEY parent, const std::wstring& name) {
        HKEY key = nullptr;
        const LSTATUS made =
            RegCreateKeyExW(parent, name.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr);
        REQUIRE(made == ERROR_SUCCESS);
        return key;
    }
    static void Register(HKEY root, const std::wstring& value) {
        const HKEY key = Create(root, std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\") +
                                          kProgram + L".exe");
        const LSTATUS set = RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                           static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
        REQUIRE(set == ERROR_SUCCESS);
    }

    HKEY hive_ = nullptr;
    HKEY user_ = nullptr;
    HKEY machine_ = nullptr;
};

// A temporary folder that is the current directory while it lives, with one batch file in it.
class ProgramFolder {
  public:
    ProgramFolder()
        : before_(fs::current_path()),
          folder_(fs::temp_directory_path() / ("smatchet_app_paths_" + std::to_string(GetCurrentProcessId()))) {
        fs::remove_all(folder_);
        fs::create_directories(folder_ / "folder.cmd");
        std::ofstream(program().string()) << "@exit /b 0\n";
        fs::current_path(folder_);
    }
    ~ProgramFolder() {
        std::error_code ignored;
        fs::current_path(before_, ignored);
        fs::remove_all(folder_, ignored);
    }
    ProgramFolder(const ProgramFolder&) = delete;
    ProgramFolder& operator=(const ProgramFolder&) = delete;

    fs::path program() const { return folder_ / "probe.cmd"; }
    fs::path directory() const { return folder_ / "folder.cmd"; }
    fs::path hive() const { return folder_ / "registry.dat"; }

  private:
    fs::path before_;
    fs::path folder_;
};

enum class Outcome { Found, NotInstalled, NotAPath, Other };

Outcome Launch(const std::string& program = "smatchet-app-paths-probe", const std::string& file = std::string()) {
    AnnotateAnalysisConfig config;
    config.P4VcExecutable = program;
    std::string reason;
    if (P4vLaunch::LaunchP4VcLike(config, "", "", !file.empty(), file, 0, "7&8", &reason)) {
        return Outcome::Other;
    }
    if (reason.find("break the command line") != std::string::npos) {
        return Outcome::Found;
    }
    if (reason.find("not a file path") != std::string::npos) {
        return Outcome::NotAPath;
    }
    return reason.find("Could not start p4vc") != std::string::npos ? Outcome::NotInstalled : Outcome::Other;
}

} // namespace

TEST_CASE("P4vLaunch: a program registered under App Paths is found") {
    const ProgramFolder folder;
    PrivateRegistry registry(folder.hive());
    const std::wstring program = folder.program().wstring();

    CHECK(Launch() == Outcome::NotInstalled);
    SUBCASE("for this user") { registry.RegisterForUser(program); }
    SUBCASE("for all users") { registry.RegisterForMachine(program); }
    SUBCASE("in quotes") { registry.RegisterForUser(L"\"" + program + L"\""); }
    SUBCASE("for all users, when this user's entry names a missing file") {
        registry.RegisterForUser(program + L".gone.cmd");
        registry.RegisterForMachine(program);
    }
    CHECK(Launch() == Outcome::Found);
}

TEST_CASE("P4vLaunch: an App Paths entry that is not the full path of a file is not used") {
    const ProgramFolder folder;
    PrivateRegistry registry(folder.hive());

    SUBCASE("a missing file") { registry.RegisterForUser(folder.program().wstring() + L".gone.cmd"); }
    SUBCASE("a folder") { registry.RegisterForUser(folder.directory().wstring()); }
    SUBCASE("a file in the current directory") { registry.RegisterForUser(L"probe.cmd"); }
    CHECK(Launch() == Outcome::NotInstalled);
}

TEST_CASE("P4vLaunch: a program or a file whose name is not valid UTF-8 or holds a NUL is refused") {
    const ProgramFolder folder;
    const std::string program = folder.program().u8string();
    CHECK(Launch(program) == Outcome::Found); // a batch file: the '&' is refused
    CHECK(Launch(program + std::string(1, '\0') + ".exe") == Outcome::NotInstalled);
    CHECK(Launch("C:\\J\xF6rg\\p4vc.exe") == Outcome::NotInstalled);
    CHECK(Launch(program, "C:\\J\xF6rg\\file.cpp") == Outcome::NotAPath);
}

#endif // _WIN32
