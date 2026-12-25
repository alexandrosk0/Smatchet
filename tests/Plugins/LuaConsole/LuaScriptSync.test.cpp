// LuaScriptSync.test.cpp — the file half of Save and Run in the Scripting window (LuaScriptSync.h), on real files: a
// newer version is never lost, a failed write keeps the old script, and only a file known to be absent counts as new.

#include "LuaScriptSync.h"

#include "../../support/DataSyncFaultScope.h"
#include "../../support/ScopedTempDir.h"

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>

#include <fstream>
#include <iterator>
#include <string>

using lua_console_detail::ScriptSyncStep;
using lua_console_detail::SyncScriptFile;
using smatchet::lua_consent::FingerprintLuaScript;

namespace {

void Put(const std::string& path, const std::string& bytes) {
    ghc::filesystem::ofstream out(ghc::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
    REQUIRE(out.is_open());
    out << bytes;
}

std::string Get(const std::string& path) {
    ghc::filesystem::ifstream in(ghc::filesystem::u8path(path), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/// A Save of `editorText` (as TextEditor returns it, with its extra line break) over a file loaded as `loaded`.
ScriptSyncRequest Edited(const std::string& path, const std::string& loaded, const std::string& editorText) {
    ScriptSyncRequest request;
    request.Name = "Run.lua";
    request.Path = path;
    request.EditorText = editorText + "\n";
    request.LoadedFingerprint = FingerprintLuaScript(loaded);
    request.EditorHasEdits = true;
    return request;
}

} // namespace

TEST_CASE("Script sync writes the edited text and reports the new version") {
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    const std::string path = dir.File("Run.lua");
    Put(path, "return 1");
    const ScriptSyncResult result = SyncScriptFile(Edited(path, "return 1", "return 2"));
    CHECK(result.Step == ScriptSyncStep::Write);
    CHECK(Get(path) == "return 2");
    CHECK(result.DiskFingerprint == FingerprintLuaScript("return 2"));
}

TEST_CASE("Script sync reads and writes a script whose name is not ASCII") {
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    const std::string path = dir.File("H\xC3\xA4kchen.lua");
    Put(path, "return 1");
    const ScriptSyncResult result = SyncScriptFile(Edited(path, "return 1", "return 2"));
    CHECK(result.Step == ScriptSyncStep::Write);
    CHECK(Get(path) == "return 2");
}

TEST_CASE("Script sync keeps the old script when the write fails, and says so") {
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    const std::string path = dir.File("Run.lua");
    Put(path, "return 1");
    const smatchet_tests::DataSyncFaultScope diskFull;
    const ScriptSyncResult result = SyncScriptFile(Edited(path, "return 1", "return 2"));
    CHECK(result.Step == ScriptSyncStep::Refuse);
    CHECK(result.Error.find("Could not write the script") != std::string::npos);
    CHECK(Get(path) == "return 1");
}

TEST_CASE("Script sync leaves a version it does not know alone until that version is confirmed") {
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    const std::string path = dir.File("Run.lua");
    Put(path, "return 'theirs'");
    ScriptSyncRequest request = Edited(path, "return 1", "return 'mine'");
    CHECK(SyncScriptFile(request).Step == ScriptSyncStep::AskOverwrite);
    CHECK(Get(path) == "return 'theirs'");

    request.OverwriteFingerprint = FingerprintLuaScript("return 'theirs'");
    CHECK(SyncScriptFile(request).Step == ScriptSyncStep::Write);
    CHECK(Get(path) == "return 'mine'");
}

TEST_CASE("Script sync shows a line that a lone carriage return would hide") {
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    const std::string path = dir.File("Run.lua");
    Put(path, "-- tidy\rhidden()");
    ScriptSyncRequest request = Edited(path, "return 1", "return 1");
    request.EditorHasEdits = false;
    const ScriptSyncResult result = SyncScriptFile(request);
    CHECK(result.Step == ScriptSyncStep::TakeDisk);
    CHECK(result.DiskText == "-- tidy\nhidden()");
}

TEST_CASE("A hooks run gets the bytes the file holds, so nothing reads it again") {
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    const std::string path = dir.File("SmatchetHooks.lua");
    Put(path, "return 1\r\n");
    ScriptSyncRequest request = Edited(path, "return 1\r\n", "return 1\n\n");
    request.Then = ScriptFollowUp::RunHooks;
    request.EditorHasEdits = false;
    CHECK(SyncScriptFile(request).FileBytes == "return 1\r\n"); // unedited: the approved bytes, not the editor's

    request.EditorHasEdits = true;
    request.EditorText = "return 2";
    CHECK(SyncScriptFile(request).FileBytes == "return 2");
    request.Then = ScriptFollowUp::Save;
    CHECK(SyncScriptFile(request).FileBytes.empty());
}

TEST_CASE("Only a script known to be absent counts as a new one") {
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    std::string text;
    CHECK(lua_console_detail::ReadScriptFile(dir.File("New.lua"), text) == LuaScriptReadStatus::NotFound);
    CHECK(SyncScriptFile(Edited(dir.File("New.lua"), "", "return 1")).Step == ScriptSyncStep::Write);
    CHECK(Get(dir.File("New.lua")) == "return 1");

    // A folder of that name is there, but it is no script: refused, not replaced.
    ghc::filesystem::create_directory(dir.File("Folder.lua"));
    CHECK(SyncScriptFile(Edited(dir.File("Folder.lua"), "", "return 1")).Step == ScriptSyncStep::Refuse);
    CHECK(ghc::filesystem::is_directory(dir.File("Folder.lua")));
}

#if !defined(_WIN32)
TEST_CASE("Saving a linked script changes its target and keeps the access rights") {
    namespace fs = ghc::filesystem;
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    const fs::path target = dir.File("target.lua");
    const fs::path link = dir.File("Run.lua");
    Put(target.string(), "return 1");
    fs::permissions(target, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read);
    fs::create_symlink(target, link);
    CHECK(SyncScriptFile(Edited(link.string(), "return 1", "return 2")).Step == ScriptSyncStep::Write);
    CHECK(fs::is_symlink(link));
    CHECK(Get(target.string()) == "return 2");
    CHECK(fs::status(target).permissions() == (fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read));
}

TEST_CASE("Saving refuses a read-only script and a link to nowhere") {
    const smatchet_tests::ScopedTempDir dir("smatchet_script_sync");
    const std::string locked = dir.File("Locked.lua");
    Put(locked, "return 1");
    ghc::filesystem::permissions(locked, ghc::filesystem::perms::owner_read);
    CHECK(SyncScriptFile(Edited(locked, "return 1", "return 2")).Step == ScriptSyncStep::Refuse);
    CHECK(Get(locked) == "return 1");

    const std::string link = dir.File("Link.lua");
    ghc::filesystem::create_symlink(dir.File("Gone.lua"), link);
    CHECK(SyncScriptFile(Edited(link, "", "return 1")).Step == ScriptSyncStep::Refuse);
    CHECK(ghc::filesystem::is_symlink(link));
}
#endif
