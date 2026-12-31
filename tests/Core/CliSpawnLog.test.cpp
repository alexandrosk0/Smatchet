// The log of a --spawn child is made and read back in a temp folder with any letters in its name.

#include "../../Source/Standalone/CliSpawnLog.h"

#include "NonAsciiFolder.h"

#include <doctest/doctest.h>

#include <cstdlib>
#include <string>

namespace {

#if defined(_WIN32)
const char* const kFolderVariable = "TMP";
#else
const char* const kFolderVariable = "TMPDIR";
#endif

void SetFolderVariable(const std::string& utf8) {
#if defined(_WIN32)
    REQUIRE(_wputenv_s(L"TMP", ghc::filesystem::path(utf8).wstring().c_str()) == 0);
#else
    REQUIRE((utf8.empty() ? ::unsetenv(kFolderVariable) : ::setenv(kFolderVariable, utf8.c_str(), 1)) == 0);
#endif
}

class FolderVariable {
  public:
    explicit FolderVariable(const std::string& utf8) : before_(smatchet::env::ReadVar(kFolderVariable)) {
        SetFolderVariable(utf8);
    }
    ~FolderVariable() { SetFolderVariable(before_); }
    FolderVariable(const FolderVariable&) = delete;
    FolderVariable& operator=(const FolderVariable&) = delete;

  private:
    std::string before_;
};

} // namespace

TEST_CASE("CliSpawnLog: the folder comes from the environment in UTF-8, and is never empty") {
    const NonAsciiFolder temp;
    {
        const FolderVariable set(temp.Path().u8string());
        CHECK(smatchet::cli::SpawnLogFolder() == temp.Path().u8string());
    }
    const FolderVariable unset("");
    CHECK_FALSE(smatchet::cli::SpawnLogFolder().empty());
}

TEST_CASE("CliSpawnLog: the tail of a log in a non-ASCII folder") {
    const NonAsciiFolder temp;
    const ghc::filesystem::path log = temp.Path() / "child.log";
    {
        ghc::filesystem::ofstream file(log, std::ios::binary);
        file << "dropped" << "end\t\xC3\r\n";
    }
    CHECK(smatchet::cli::ReadChildLogTailSanitized(log.u8string(), 7) == "end\t?\n\n");
    CHECK(smatchet::cli::ReadChildLogTailSanitized(log.u8string(), 100) == "droppedend\t?\n\n");
    CHECK(smatchet::cli::ReadChildLogTailSanitized((temp.Path() / "none.log").u8string(), 7).empty());
}
