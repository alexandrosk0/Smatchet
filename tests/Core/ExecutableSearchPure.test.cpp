// The rules for finding a program named without a folder on Windows (#3157): never in the current directory.

#include "ExecutableSearchPure.h"

#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

using smatchet::executable_search::FindInFolders;
using smatchet::executable_search::IsBareName;
using smatchet::executable_search::IsFullyQualified;
using smatchet::executable_search::TrustedFolders;

namespace {

struct FakeDisk {
    std::set<std::wstring> files;
    bool operator()(const std::wstring& path) const { return files.count(path) != 0; }
};

std::vector<std::wstring> FromPathVariable(const std::wstring& path) { return TrustedFolders(L"", L"", L"", path); }

} // namespace

TEST_CASE("ExecutableSearch: only a path that does not depend on the current directory is fully qualified") {
    CHECK(IsFullyQualified(L"C:\\Program Files\\Perforce"));
    CHECK(IsFullyQualified(L"c:/tools"));
    CHECK(IsFullyQualified(L"\\\\server\\share"));
    CHECK_FALSE(IsFullyQualified(L""));
    CHECK_FALSE(IsFullyQualified(L"."));
    CHECK_FALSE(IsFullyQualified(L".."));
    CHECK_FALSE(IsFullyQualified(L"tools"));
    CHECK_FALSE(IsFullyQualified(L"\\tools"));   // the current drive's root
    CHECK_FALSE(IsFullyQualified(L"C:"));        // that drive's current directory
    CHECK_FALSE(IsFullyQualified(L"C:tools"));   // relative to it
    CHECK_FALSE(IsFullyQualified(L"1:\\tools")); // not a drive letter
    CHECK_FALSE(IsFullyQualified(L"\\\\"));
}

TEST_CASE("ExecutableSearch: a path that changes with the current directory is told from a full one and a bare name") {
    using smatchet::executable_search::DependsOnCurrentDirectory;
    for (const wchar_t* path : {L".\\p4.exe", L"..\\p4.exe", L"tools/p4.exe", L"\\tools\\p4.exe", L"C:p4.exe"}) {
        CHECK(DependsOnCurrentDirectory(path));
    }
    for (const wchar_t* path : {L"", L"p4", L"p4.exe", L"C:\\tools\\p4.exe", L"\\\\server\\share\\p4.exe"}) {
        CHECK_FALSE(DependsOnCurrentDirectory(path));
    }
}

TEST_CASE("ExecutableSearch: one pair of quotes around a path is dropped") {
    using smatchet::executable_search::WithoutQuotes;
    CHECK(WithoutQuotes(L"\"C:\\Program Files\\p4vc.exe\"") == L"C:\\Program Files\\p4vc.exe");
    CHECK(WithoutQuotes(L"p4vc") == L"p4vc");
    CHECK(WithoutQuotes(L"\"p4vc") == L"\"p4vc");
    CHECK(WithoutQuotes(L"\"") == L"\"");
    CHECK(WithoutQuotes(L"\"\"").empty());
}

TEST_CASE("ExecutableSearch: a program setting starts a full path, searches for a name and refuses the rest") {
    using smatchet::executable_search::ChooseProgram;
    using Kind = smatchet::executable_search::ProgramChoice::Kind;
    CHECK(ChooseProgram(L"p4vc").kind == Kind::Search);
    CHECK(ChooseProgram(L"\"p4vc.exe\"").kind == Kind::Search);
    CHECK(ChooseProgram(L"\"p4vc.exe\"").name == L"p4vc.exe");
    CHECK(ChooseProgram(L"\"C:\\Program Files\\p4vc.exe\"").kind == Kind::FullPath);
    CHECK(ChooseProgram(L"\"C:\\Program Files\\p4vc.exe\"").name == L"C:\\Program Files\\p4vc.exe");
    for (const wchar_t* setting :
         {L"", L".\\p4vc.exe", L"\".\\p4vc.exe\"", L"bin/p4vc.exe", L"\\p4vc.exe", L"C:p4vc.exe", L"shell:p4vc"}) {
        CHECK(ChooseProgram(setting).kind == Kind::Refused);
    }
}

TEST_CASE("ExecutableSearch: a name with a folder or drive is not searched for") {
    CHECK(IsBareName(L"p4"));
    CHECK(IsBareName(L"p4.exe"));
    CHECK_FALSE(IsBareName(L""));
    CHECK_FALSE(IsBareName(L".\\p4.exe"));
    CHECK_FALSE(IsBareName(L"bin/p4.exe"));
    CHECK_FALSE(IsBareName(L"C:p4.exe"));
}

TEST_CASE("ExecutableSearch: PATH entries that mean the current directory are left out") {
    CHECK(FromPathVariable(L";.;C:\\Perforce;;tools;C:rel;\\root;") == std::vector<std::wstring>{L"C:\\Perforce"});
    CHECK(FromPathVariable(L"").empty());
}

TEST_CASE("ExecutableSearch: a quoted PATH entry loses its quotes and keeps its semicolon") {
    const std::vector<std::wstring> expected{L"C:\\a;b", L"D:\\c"};
    CHECK(FromPathVariable(L"\"C:\\a;b\";D:\\c") == expected);
}

TEST_CASE("ExecutableSearch: a quote without a partner does not swallow the entries after it") {
    const std::vector<std::wstring> folders = FromPathVariable(L"C:\\a\";C:\\Perforce;C:\\b");
    CHECK(folders == std::vector<std::wstring>{L"C:\\a", L"C:\\Perforce", L"C:\\b"});
}

TEST_CASE("ExecutableSearch: the app, system and Windows folders come before PATH") {
    const std::vector<std::wstring> expected{L"C:\\App", L"C:\\Windows\\System32", L"C:\\Windows", L"D:\\p4"};
    CHECK(TrustedFolders(L"C:\\App", L"C:\\Windows\\System32", L"C:\\Windows", L"D:\\p4") == expected);
}

TEST_CASE("ExecutableSearch: a planted p4.exe in the current directory is not found, the installed one is") {
    FakeDisk disk;
    disk.files = {L"p4.exe", L".\\p4.exe", L"C:\\Downloads\\p4.exe", L"C:\\Perforce\\p4.exe"};
    const std::vector<std::wstring> folders = FromPathVariable(L".;;C:\\Perforce");
    CHECK(FindInFolders(L"p4", folders, {L".exe"}, disk) == L"C:\\Perforce\\p4.exe");

    disk.files.erase(L"C:\\Perforce\\p4.exe");
    CHECK(FindInFolders(L"p4", folders, {L".exe"}, disk).empty());
}

TEST_CASE("ExecutableSearch: the extension is added only to a name without one, and the first match wins") {
    FakeDisk disk;
    disk.files = {L"C:\\a\\p4vc.bat", L"C:\\b\\p4vc.exe", L"C:\\b\\p4vc.bat", L"C:\\b\\p4vc"};
    const std::vector<std::wstring> both{L"C:\\a\\", L"C:\\b"};
    CHECK(FindInFolders(L"p4vc", both, {L".exe", L".bat"}, disk) == L"C:\\a\\p4vc.bat");
    CHECK(FindInFolders(L"p4vc", {L"C:\\b"}, {L".exe", L".bat"}, disk) == L"C:\\b\\p4vc.exe");
    CHECK(FindInFolders(L"p4vc.bat", {L"C:\\b"}, {L".exe"}, disk) == L"C:\\b\\p4vc.bat");
    CHECK(FindInFolders(L"p4vc.com", {L"C:\\b"}, {L".exe"}, disk).empty());
    CHECK(FindInFolders(L"C:\\b\\p4vc.exe", {L"C:\\b"}, {L".exe"}, disk).empty()); // not a bare name
}

TEST_CASE("a batch file is known by its extension, whatever Windows drops after it") {
    using smatchet::executable_search::IsBatchFile;
    for (const char* path : {"p4.bat", "C:\\a b\\P4.CMD", "C:\\p4.bat.", "C:\\p4.cmd . .", ".bat"}) {
        CAPTURE(path);
        CHECK(IsBatchFile(path));
    }
    for (const char* path : {"", ".", "bat", "p4.exe", "C:\\x.bat\\p4.exe", "p4.bat.exe", "p4"}) {
        CAPTURE(path);
        CHECK_FALSE(IsBatchFile(path));
    }
}

TEST_CASE("the path of a batch file may hold what cmd.exe leaves alone in quotes") {
    using smatchet::executable_search::BatchPathForCmd;
    for (const char* path : {"C:\\R&D\\p4.bat", "C:\\a^b (1)\\p4.bat", "C:\\hey! you!\\p4.bat", "C:\\a,b;c=d\\p4.bat",
                             "\\\\server\\share\\p4.bat"}) {
        CAPTURE(path);
        CHECK(BatchPathForCmd(path) == path);
    }
    CHECK(BatchPathForCmd("C:/R&D/p4.bat . ") == "C:\\R&D\\p4.bat");
    CHECK(BatchPathForCmd("//server/share/p4.bat") == "\\\\server\\share\\p4.bat");
    for (const char* path : {"", "C:\\100%\\p4.bat", "C:\\%TEMP%\\p4.bat", "C:\\a\"b\\p4.bat", "C:\\a\nb\\p4.bat",
                             "\\\\?\\C:\\p4.bat", "//./C:/p4.bat", "C:\\p4.exe:p4.bat"}) {
        CAPTURE(path);
        CHECK(BatchPathForCmd(path).empty());
    }
    CHECK(BatchPathForCmd(std::string("C:\\p4.bat\0x", 11)).empty());
}

TEST_CASE("an argument with a control character never goes to a batch file") {
    using smatchet::executable_search::HasCmdMetaCharacter;
    for (const char* value : {"a\nb", "a\rb", "a\fb", "a\x1a", "a\tb"}) {
        CHECK(HasCmdMetaCharacter(value));
    }
    CHECK(HasCmdMetaCharacter(std::string("a\0b", 3)));
    CHECK_FALSE(HasCmdMetaCharacter("//depot/\xC3\xA9 (1)/a;b,c=d.cpp"));
}

TEST_CASE("a file from the internet is known by its zone") {
    using smatchet::executable_search::NamesInternetZone;
    CHECK(NamesInternetZone("[ZoneTransfer]\r\nZoneId=3\r\nHostUrl=about:internet\r\n"));
    CHECK(NamesInternetZone("[ZoneTransfer]\nzoneid=4"));
    for (const char* text : {"", "[ZoneTransfer]\r\nZoneId=0\r\n", "[ZoneTransfer]\r\nZoneId=2", "ZoneId=", "3"}) {
        CAPTURE(text);
        CHECK_FALSE(NamesInternetZone(text));
    }
}
