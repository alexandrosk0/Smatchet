// LuaScriptLibraryService — the Lua script-file + consent cluster moved out of AppController. Every case
// runs against an isolated config (TestEnvGuard) and a throwaway scripts directory (ScopedTempDir) that
// the fake deps report as the latched root, so nothing outside the test rig's disk seams is touched.

#include "Config/ConfigManager.h"
#include "LuaScriptLibraryService.h"

#include "../support/DataSyncFaultScope.h"
#include "../support/FakeLuaScriptLibraryDeps.h"
#include "../support/ScopedTempDir.h"
#include "../support/TestEnvGuard.h"

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

using smatchet::lua_consent::EditorScriptVersion;
using smatchet::lua_consent::FingerprintLuaScript;
using smatchet_tests::DataSyncFaultScope;
using smatchet_tests::FakeLuaScriptLibraryDeps;
using smatchet_tests::ScopedTempDir;
using smatchet_tests::TestEnvGuard;

namespace {

void WriteFile(const std::string& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out.is_open());
    out << bytes;
}

// Resets the process-wide runtime asset directory to the rig's raw default ("") on exit. Not a save/restore:
// GetRuntimeAssetDirectory() returns the user-data directory when the raw value is empty, so restoring the
// getter's value would pin every later test to this test's (deleted) TestEnvGuard directory. Same reset as
// ConfigManager.test.cpp.
class RuntimeAssetDirGuard {
  public:
    RuntimeAssetDirGuard() = default;
    ~RuntimeAssetDirGuard() { ConfigManager::SetRuntimeAssetDirectory(""); }
    RuntimeAssetDirGuard(const RuntimeAssetDirGuard&) = delete;
    RuntimeAssetDirGuard& operator=(const RuntimeAssetDirGuard&) = delete;
};

// Sets SMATCHET_LUA_CONSENT for the scope (nullptr = unset) and restores the value the process started the
// scope with, so an operator's exported kill-switch neither breaks these cases nor is lost for later tests.
// The kill-switch is read on every consent check, never cached.
class LuaConsentEnvGuard {
  public:
    explicit LuaConsentEnvGuard(const char* value) {
        const char* prior = std::getenv("SMATCHET_LUA_CONSENT");
        hadPrior_ = prior != nullptr;
        if (hadPrior_) {
            prior_ = prior;
        }
        Set(value);
    }
    ~LuaConsentEnvGuard() { Set(hadPrior_ ? prior_.c_str() : nullptr); }
    LuaConsentEnvGuard(const LuaConsentEnvGuard&) = delete;
    LuaConsentEnvGuard& operator=(const LuaConsentEnvGuard&) = delete;

  private:
    bool hadPrior_ = false;
    std::string prior_;

    static void Set(const char* value) {
#if defined(_WIN32)
        ::_putenv_s("SMATCHET_LUA_CONSENT", value != nullptr ? value : "");
#else
        if (value != nullptr) {
            ::setenv("SMATCHET_LUA_CONSENT", value, 1);
        } else {
            ::unsetenv("SMATCHET_LUA_CONSENT");
        }
#endif
    }
};

struct Fixture {
    TestEnvGuard env;
    LuaConsentEnvGuard consentGateOn{nullptr}; // the gate's verdicts below assume no env kill-switch
    ScopedTempDir scripts{"smatchet_lua_lib_"};
    FakeLuaScriptLibraryDeps deps;
    LuaScriptLibraryService service{deps};

    Fixture() { deps.LatchedDir = scripts.Path() + "/"; }

    std::string Script(const std::string& name, const std::string& bytes) {
        const std::string path = scripts.File(name);
        WriteFile(path, bytes);
        return deps.LatchedDir + name;
    }
};

} // namespace

TEST_CASE("LuaScriptLibraryService resolves names under the latched root and blocks suspicious ones") {
    Fixture f;
    CHECK(f.service.ResolveLuaScriptPath("a.lua") == f.deps.LatchedDir + "a.lua");
    CHECK(f.service.ResolveLuaScriptPath("").empty());
    CHECK(f.service.ResolveLuaScriptPath("../x.lua").empty());
    CHECK(f.service.ResolveLuaScriptPath("C:x.lua").empty());
    CHECK(f.service.ResolveLuaScriptPath("/x.lua").empty());
    CHECK(f.service.ResolveLuaScriptPath("\\x.lua").empty());
    CHECK(f.service.HasLuaScriptsDirectory());
}

// The fully-unconfigured (empty) root is pinned by LuaScriptsRootPure.test.cpp; inside the rig the asset
// directory falls back to TestEnvGuard's user-data directory, so it cannot be emptied here without
// un-sandboxing config. What the service owns is the pre-Initialize fallback itself.
TEST_CASE("LuaScriptLibraryService derives the root from the asset directory before the latch is set (#2144)") {
    TestEnvGuard env;
    ScopedTempDir assets{"smatchet_lua_assets_"};
    RuntimeAssetDirGuard assetGuard;
    ConfigManager::SetRuntimeAssetDirectory(assets.Path());
    FakeLuaScriptLibraryDeps deps; // LatchedDir empty: the OnEarlyInit window
    LuaScriptLibraryService service(deps);

    const std::string root = service.LuaScriptsRootDirectory();
    CHECK(root == ConfigManager::GetRuntimeAssetDirectory() + "Scripts/");
    CHECK(service.HasLuaScriptsDirectory());
    CHECK(service.ResolveLuaScriptPath("a.lua") == root + "a.lua");
    CHECK(service.ListLuaScriptFiles().empty()); // Scripts/ does not exist yet: empty, no throw
}

TEST_CASE("LuaScriptLibraryService reads the latch on every call, never a cached copy") {
    Fixture f;
    const std::string first = f.deps.LatchedDir;
    CHECK(f.service.LuaScriptsRootDirectory() == first);
    f.deps.LatchedDir = first + "nested/";
    CHECK(f.service.LuaScriptsRootDirectory() == first + "nested/");
}

TEST_CASE("LuaScriptLibraryService lists *.lua files sorted, case-insensitive, regular files only") {
    Fixture f;
    f.Script("B.lua", "-- b");
    f.Script("a.LUA", "-- a");
    f.Script("x.txt", "not lua");
    f.Script(".lua", "too short a name");
    ghc::filesystem::create_directory(f.scripts.File("dir.lua"));

    const std::vector<std::string> files = f.service.ListLuaScriptFiles();
    REQUIRE(files.size() == 2u);
    CHECK(files[0] == "B.lua");
    CHECK(files[1] == "a.LUA");
}

TEST_CASE("LuaScriptLibraryService blocks an unapproved script and asks for the window only when interactive") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('a')");

    std::string reason;
    CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
    CHECK(reason.find("not approved") != std::string::npos);
    CHECK(reason.find("command palette") != std::string::npos);
    // The reason can reach an MCP client: it must not say how to turn the check off.
    CHECK(reason.find("lua_script_consent_enforced") == std::string::npos);
    CHECK(f.deps.ScriptingWindowRequests.load() == 0);

    CHECK_FALSE(f.service.IsLuaScriptConsented(path, true, reason));
    CHECK(f.deps.ScriptingWindowRequests.load() == 1);
}

TEST_CASE("LuaScriptLibraryService hands back the approved bytes, and none on a refusal") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('v1')");
    std::string bytes = "stale";
    std::string reason;
    CHECK_FALSE(f.service.ReadConsentedLuaScript(path, bytes, reason));
    CHECK(bytes.empty());
    CHECK(reason.find("not approved") != std::string::npos);
    // This is the read behind a script run over MCP, so the client sees this text.
    CHECK(reason.find("lua_script_consent_enforced") == std::string::npos);
    CHECK(reason.find("SMATCHET_LUA_CONSENT") == std::string::npos);
    CHECK(f.deps.ScriptingWindowRequests.load() == 0);

    REQUIRE(f.service.ApproveLuaScript("a.lua").has_value());
    CHECK(f.service.ReadConsentedLuaScript(path, bytes, reason));
    CHECK(bytes == "print('v1')");
    CHECK(reason.empty());

    bytes = "stale";
    CHECK_FALSE(f.service.ReadConsentedLuaScript(f.deps.LatchedDir + "missing.lua", bytes, reason));
    CHECK(bytes.empty());
    CHECK(reason == LuaScriptLibraryService::kConsentUnreadableReason);
    CHECK_FALSE(f.service.ReadConsentedLuaScript("", bytes, reason));

    // The size limit holds whether or not approval is enforced, so the reason names it.
    const LuaConsentEnvGuard consentOff("off");
    const std::string large = f.Script("large.lua", std::string(8u * 1024u * 1024u + 1u, ' '));
    CHECK_FALSE(f.service.ReadConsentedLuaScript(large, bytes, reason));
    CHECK(bytes.empty());
    CHECK(reason.find("8 MiB") != std::string::npos);
}

TEST_CASE("LuaScriptLibraryService refuses an unreadable or empty path") {
    Fixture f;
    std::string reason;
    CHECK_FALSE(f.service.IsLuaScriptConsented("", true, reason));
    CHECK(reason == "invalid script path");
    CHECK(f.deps.ScriptingWindowRequests.load() == 0);

    CHECK_FALSE(f.service.IsLuaScriptConsented(f.deps.LatchedDir + "missing.lua", true, reason));
    CHECK(reason == LuaScriptLibraryService::kConsentUnreadableReason);
    CHECK(f.deps.ScriptingWindowRequests.load() == 1);
}

TEST_CASE("LuaScriptLibraryService approve consents the current bytes; an edit or a revoke blocks again") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('v1')");

    const VoidResult approved = f.service.ApproveLuaScript("a.lua");
    REQUIRE(approved.has_value());
    std::string reason;
    CHECK(f.service.IsLuaScriptConsented(path, false, reason));
    CHECK(ConfigManager::Load().LuaScriptConsentInitialized);
    const std::vector<std::string> listed = f.service.ListApprovedLuaScriptPaths();
    CHECK(std::find(listed.begin(), listed.end(), path) != listed.end());

    WriteFile(f.scripts.File("a.lua"), "print('v2')");
    CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));

    REQUIRE(f.service.ApproveLuaScript("a.lua").has_value());
    CHECK(f.service.IsLuaScriptConsented(path, false, reason));
    const std::uint64_t snapshotBeforeRevoke = f.service.RevokeSnapshot();
    CHECK(f.service.MayRunApprovedFrom(snapshotBeforeRevoke));
    REQUIRE(f.service.RevokeLuaScript("a.lua").has_value());
    // A run queued after the approve above must not go ahead (AppController::RunApprovedLuaSetupScript).
    CHECK_FALSE(f.service.MayRunApprovedFrom(snapshotBeforeRevoke));
    CHECK(f.service.MayRunApprovedFrom(f.service.RevokeSnapshot()));
    CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
    const std::vector<std::string> afterRevoke = f.service.ListApprovedLuaScriptPaths();
    CHECK(std::find(afterRevoke.begin(), afterRevoke.end(), path) == afterRevoke.end());

    // An approve that snapshotted before the revoke must not store the revoked approval again.
    REQUIRE_FALSE(
        f.service.CheckSetupScriptConsent(path, "print('v2')", reason)); // the startup gate held this version back
    std::string resolved;
    std::string bytes;
    const VoidResult stale = f.service.ApproveLuaScriptReturningBytes(
        "a.lua", EditorScriptVersion{}, f.service.HeldBackVersion("a.lua"), snapshotBeforeRevoke, resolved, bytes);
    REQUIRE_FALSE(stale.has_value());
    CHECK(stale.error().find("revoke happened while approving") != std::string::npos);
    CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
    // A fresh approve after the revoke is stored.
    REQUIRE(f.service
                .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{}, f.service.HeldBackVersion("a.lua"),
                                                f.service.RevokeSnapshot(), resolved, bytes)
                .has_value());
    CHECK(f.service.IsLuaScriptConsented(path, false, reason));
    CHECK(bytes == "print('v2')");
}

TEST_CASE("Approve and run refuses a script that changed since it was held back") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('v1')");
    std::string reason;
    std::string resolved;
    std::string bytes;

    SUBCASE("unchanged: the first click approves and runs the held-back version") {
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')", reason));
        REQUIRE(f.service
                    .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{}, f.service.HeldBackVersion("a.lua"),
                                                    f.service.RevokeSnapshot(), resolved, bytes)
                    .has_value());
        CHECK(bytes == "print('v1')");
        CHECK(resolved == path);
        CHECK(f.service.IsLuaScriptConsented(path, false, reason));
    }
    SUBCASE("approved but the queued run was dropped: a second click is not called a change") {
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')", reason));
        for (int click = 0; click < 2; ++click) {
            REQUIRE(f.service
                        .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{},
                                                        f.service.HeldBackVersion("a.lua"), f.service.RevokeSnapshot(),
                                                        resolved, bytes)
                        .has_value());
        }
    }
    SUBCASE("changed on disk: refused once, then the version now on disk is approved") {
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')", reason));
        WriteFile(f.scripts.File("a.lua"), "print('v2')");

        const VoidResult refused =
            f.service.ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{}, f.service.HeldBackVersion("a.lua"),
                                                     f.service.RevokeSnapshot(), resolved, bytes);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().find("changed since it was held back") != std::string::npos);
        CHECK(bytes.empty());
        CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());

        REQUIRE(f.service
                    .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{}, f.service.HeldBackVersion("a.lua"),
                                                    f.service.RevokeSnapshot(), resolved, bytes)
                    .has_value());
        CHECK(bytes == "print('v2')");
        CHECK(f.service.IsLuaScriptConsented(path, false, reason));
    }
    SUBCASE("changed again after the refusal: refused again") {
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')", reason));
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE_FALSE(f.service
                          .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{},
                                                          f.service.HeldBackVersion("a.lua"),
                                                          f.service.RevokeSnapshot(), resolved, bytes)
                          .has_value());
        WriteFile(f.scripts.File("a.lua"), "print('v3')");
        REQUIRE_FALSE(f.service
                          .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{},
                                                          f.service.HeldBackVersion("a.lua"),
                                                          f.service.RevokeSnapshot(), resolved, bytes)
                          .has_value());
        CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
    }
    SUBCASE("nothing held back in this process: refused once, like a change") {
        REQUIRE_FALSE(f.service
                          .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{},
                                                          f.service.HeldBackVersion("a.lua"),
                                                          f.service.RevokeSnapshot(), resolved, bytes)
                          .has_value());
        REQUIRE(f.service
                    .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{}, f.service.HeldBackVersion("a.lua"),
                                                    f.service.RevokeSnapshot(), resolved, bytes)
                    .has_value());
        CHECK(bytes == "print('v1')");
    }
    SUBCASE("a later hold-back replaces the earlier one") {
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')", reason));
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE_FALSE(
            f.service.CheckSetupScriptConsent(path, "print('v2')", reason)); // a reload held the new version back
        REQUIRE(f.service
                    .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{}, f.service.HeldBackVersion("a.lua"),
                                                    f.service.RevokeSnapshot(), resolved, bytes)
                    .has_value());
        CHECK(bytes == "print('v2')");
    }
    SUBCASE("a hold-back between the click and the approve does not change what the click approves") {
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')", reason));
        const std::string clicked = f.service.HeldBackVersion("a.lua");
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v2')", reason)); // a reload
        REQUIRE_FALSE(f.service
                          .ApproveLuaScriptReturningBytes("a.lua", EditorScriptVersion{}, clicked,
                                                          f.service.RevokeSnapshot(), resolved, bytes)
                          .has_value());
        CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());
    }
    SUBCASE("the approve command approves the version on disk, whatever was held back") {
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')", reason));
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE(f.service.ApproveLuaScript("a.lua").has_value());
        CHECK(f.service.IsLuaScriptConsented(path, false, reason));
    }
}

TEST_CASE("Approve and run approves only the version open in the Scripting editor") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('v1')\r\n");
    std::string reason;
    std::string resolved;
    std::string bytes;
    const auto loaded = [](const std::string& rawFileBytes) {
        EditorScriptVersion v;
        v.Source = EditorScriptVersion::Kind::LoadedFile;
        v.ScriptName = "a.lua";
        v.Sha256 = FingerprintLuaScript(rawFileBytes);
        return v;
    };
    const auto click = [&](const EditorScriptVersion& editor) {
        return f.service.ApproveLuaScriptReturningBytes("a.lua", editor, f.service.HeldBackVersion("a.lua"),
                                                        f.service.RevokeSnapshot(), resolved, bytes);
    };
    REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')\r\n", reason));

    SUBCASE("the loaded version is approved on the first click") {
        REQUIRE(click(loaded("print('v1')\r\n")).has_value());
        CHECK(bytes == "print('v1')\r\n");
        CHECK(f.service.IsLuaScriptConsented(path, false, reason));
    }
    SUBCASE("changed after a refusal, reloaded, then back to the earlier version: still refused") {
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE_FALSE(click(loaded("print('v1')\r\n")).has_value()); // the editor still shows v1
        WriteFile(f.scripts.File("a.lua"), "print('v3')");
        const EditorScriptVersion reviewed = loaded("print('v3')"); // Reload from disk
        WriteFile(f.scripts.File("a.lua"), "print('v2')");          // the version on disk at the refusal
        for (int i = 0; i < 2; ++i) {                               // no number of clicks gets it through
            const VoidResult refused = click(reviewed);
            REQUIRE_FALSE(refused.has_value());
            CHECK(refused.error().find("not the version shown in the Scripting editor") != std::string::npos);
        }
        CHECK(bytes.empty());
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());

        REQUIRE(click(loaded("print('v2')")).has_value()); // reloaded again: now it was shown
        CHECK(bytes == "print('v2')");
    }
    SUBCASE("a hooks reload holds back a newer version while the editor shows the older text (#2901)") {
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v2')", reason));
        REQUIRE_FALSE(click(loaded("print('v1')\r\n")).has_value());
        REQUIRE_FALSE(click(loaded("print('v1')\r\n")).has_value());
        CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());
    }
    SUBCASE("an editor refusal does not become the version a click without the editor approves") {
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE_FALSE(click(loaded("print('v1')\r\n")).has_value());
        CHECK(f.service.HeldBackVersion("a.lua").empty());
        REQUIRE_FALSE(click(EditorScriptVersion{}).has_value()); // the user switched to another script
    }
    SUBCASE("an editor refusal also drops the version held back before it") {
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        const EditorScriptVersion reviewed = loaded("print('v2')");
        WriteFile(f.scripts.File("a.lua"), "print('v3')");
        REQUIRE_FALSE(click(reviewed).has_value());
        WriteFile(f.scripts.File("a.lua"), "print('v1')\r\n"); // held back at the start, never in the editor
        REQUIRE_FALSE(click(EditorScriptVersion{}).has_value());
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());
    }
    SUBCASE("a click with the editor open that cannot read the file also drops the held-back version") {
        std::remove(f.scripts.File("a.lua").c_str());
        REQUIRE_FALSE(click(loaded("print('v1')\r\n")).has_value());
        CHECK(f.service.HeldBackVersion("a.lua").empty());
        WriteFile(f.scripts.File("a.lua"), "print('v1')\r\n");
        REQUIRE_FALSE(click(EditorScriptVersion{}).has_value()); // the user switched to another script
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());
    }
    SUBCASE("a click without the editor that cannot read the file keeps the held-back version") {
        std::remove(f.scripts.File("a.lua").c_str());
        REQUIRE_FALSE(click(EditorScriptVersion{}).has_value());
        WriteFile(f.scripts.File("a.lua"), "print('v1')\r\n");
        CHECK(click(EditorScriptVersion{}).has_value());
    }
    SUBCASE("another version opened in the editor: the version held back before it is not approved") {
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        f.service.NoteVersionInEditor("A.LUA", FingerprintLuaScript("print('v2')")); // another spelling of the name
        CHECK(f.service.HeldBackVersion("a.lua").empty());
        WriteFile(f.scripts.File("a.lua"), "print('v1')\r\n"); // the version held back at the start
        for (int i = 0; i < 2; ++i) {
            REQUIRE_FALSE(click(EditorScriptVersion{}).has_value()); // the user switched to another script
        }
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());

        WriteFile(f.scripts.File("a.lua"), "print('v2')"); // the version that was open
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v2')", reason));
        REQUIRE(click(EditorScriptVersion{}).has_value());
        CHECK(bytes == "print('v2')");
    }
    SUBCASE("a reload holds back a newer version after the user opened an older one and moved on") {
        f.service.NoteVersionInEditor("a.lua", FingerprintLuaScript("print('v1')\r\n"));
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v2')", reason));
        for (int i = 0; i < 2; ++i) {
            REQUIRE_FALSE(click(EditorScriptVersion{}).has_value());
        }
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());
    }
    SUBCASE("the held-back version opened in the editor, or another script, keeps it") {
        f.service.NoteVersionInEditor("a.lua", FingerprintLuaScript("print('v1')\r\n"));
        f.service.NoteVersionInEditor("b.lua", FingerprintLuaScript("print('b')"));
        REQUIRE(click(EditorScriptVersion{}).has_value());
        CHECK(bytes == "print('v1')\r\n");
    }
    SUBCASE("the editor found no file: no held-back version is approved") {
        f.service.NoteVersionInEditor("a.lua", std::string());
        CHECK(f.service.HeldBackVersion("a.lua").empty());
        CHECK(f.service.IsHeldBack("a.lua", FingerprintLuaScript("print('v1')\r\n"))); // still the one held back
        CHECK_FALSE(f.service.IsHeldBack("a.lua", FingerprintLuaScript("print('v2')")));
        CHECK_FALSE(f.service.IsHeldBack("b.lua", std::string()));
    }
    SUBCASE("the editor showed edited or saved text: only a version it showed as loaded is approved later") {
        f.service.NoteVersionInEditor("a.lua", std::string()); // edited before the loaded text was visible
        for (int i = 0; i < 2; ++i) {
            REQUIRE_FALSE(click(EditorScriptVersion{}).has_value());
        }
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());

        f.service.NoteVersionInEditor("a.lua", FingerprintLuaScript("print('v1')\r\n"));
        f.service.NoteVersionInEditor("a.lua", std::string()); // edits do not discard the version seen before
        REQUIRE(click(EditorScriptVersion{}).has_value());
        CHECK(bytes == "print('v1')\r\n");
    }
    SUBCASE("saved in the editor: approved without a second click, unless the file changed since") {
        EditorScriptVersion saved;
        saved.Source = EditorScriptVersion::Kind::SavedText;
        saved.ScriptName = "a.lua";
        saved.SavedBytes = "print('mine')";
        WriteFile(f.scripts.File("a.lua"), "print('theirs')");
        REQUIRE_FALSE(click(saved).has_value());
        WriteFile(f.scripts.File("a.lua"), "print('mine')");
        REQUIRE(click(saved).has_value());
        CHECK(bytes == "print('mine')");
    }
    SUBCASE("the editor shows the new-file text: a file that appears later is refused") {
        EditorScriptVersion noFile;
        noFile.Source = EditorScriptVersion::Kind::LoadedFile;
        noFile.ScriptName = "a.lua";
        REQUIRE_FALSE(click(noFile).has_value());
    }
}

TEST_CASE("The editor's version counts only for the file the editor shows") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('v1')");
    std::string reason;
    std::string resolved;
    std::string bytes;
    EditorScriptVersion editor; // the editor shows b.lua, which holds v2
    editor.Source = EditorScriptVersion::Kind::LoadedFile;
    editor.ScriptName = "b.lua";
    editor.Sha256 = FingerprintLuaScript("print('v2')");
    REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, "print('v1')", reason));
    const auto click = [&] {
        return f.service.ApproveLuaScriptReturningBytes("a.lua", editor, f.service.HeldBackVersion("a.lua"),
                                                        f.service.RevokeSnapshot(), resolved, bytes);
    };

    SUBCASE("another file: refused, whatever its bytes") {
        // Also what one file looks like when it is written while the two names are compared.
        f.Script("b.lua", "print('v2')");
        REQUIRE_FALSE(click().has_value()); // the held-back version is not approvable without the editor either
        CHECK(f.service.HeldBackVersion("a.lua").empty());
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        const VoidResult refused = click();
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().find("Pick a.lua") != std::string::npos);
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());

        editor.ScriptName = "a.lua"; // picked, so the editor shows it
        CHECK(click().has_value());
    }
    SUBCASE("a second name of the same file: the editor's version decides") {
        std::error_code ec;
        ghc::filesystem::create_hard_link(path, f.scripts.File("b.lua"), ec);
        REQUIRE_FALSE(ec);
        REQUIRE_FALSE(click().has_value()); // the file holds v1, the editor shows v2
        WriteFile(f.scripts.File("a.lua"), "print('v2')");
        REQUIRE(click().has_value());
        CHECK(bytes == "print('v2')");
    }
    SUBCASE("the file the editor shows is gone, so nothing tells: refused") {
        for (int i = 0; i < 2; ++i) {
            REQUIRE_FALSE(click().has_value());
        }
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());
    }
}

TEST_CASE("No approve accepts a script with a NUL byte") {
    Fixture f;
    const std::string raw("print('a\0b')", 12);
    const std::string path = f.Script("a.lua", raw);
    std::string reason;
    std::string resolved;
    std::string bytes;
    REQUIRE_FALSE(f.service.CheckSetupScriptConsent(path, raw, reason));

    EditorScriptVersion loaded;
    loaded.Source = EditorScriptVersion::Kind::LoadedFile;
    loaded.ScriptName = "a.lua";
    loaded.Sha256 = FingerprintLuaScript(raw);
    for (const EditorScriptVersion& editor : {loaded, EditorScriptVersion{}}) {
        const VoidResult refused = f.service.ApproveLuaScriptReturningBytes(
            "a.lua", editor, f.service.HeldBackVersion("a.lua"), f.service.RevokeSnapshot(), resolved, bytes);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().find("NUL byte") != std::string::npos);
    }
    CHECK_FALSE(f.service.ApproveLuaScript("a.lua").has_value());
    CHECK(bytes.empty());
    CHECK(f.service.ListApprovedLuaScriptPaths().empty());
}

TEST_CASE("LuaScriptLibraryService reports an approve or a revoke that could not be saved") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('a')");
    std::string reason;

    SUBCASE("approve") {
        DataSyncFaultScope fault;
        const VoidResult approved = f.service.ApproveLuaScript("a.lua");
        REQUIRE_FALSE(approved.has_value());
        CHECK(approved.error().find("could not be saved") != std::string::npos);
        CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
    }
    SUBCASE("revoke of a readable script") {
        REQUIRE(f.service.ApproveLuaScript("a.lua").has_value());
        DataSyncFaultScope fault;
        const VoidResult revoked = f.service.RevokeLuaScript("a.lua");
        REQUIRE_FALSE(revoked.has_value());
        CHECK(revoked.error().find("could not be saved") != std::string::npos);
        CHECK(f.service.IsLuaScriptConsented(path, false, reason)); // what the error warns about

        fault.Clear();
        REQUIRE(f.service.RevokeLuaScript("a.lua").has_value());
        CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
    }
    SUBCASE("revoke of an unreadable script") {
        REQUIRE(f.service.ApproveLuaScript("a.lua").has_value());
        ghc::filesystem::remove(f.scripts.File("a.lua"));
        DataSyncFaultScope fault;
        REQUIRE_FALSE(f.service.RevokeLuaScript("a.lua").has_value());
        CHECK(f.service.ListApprovedLuaScriptPaths().size() == 1u);

        fault.Clear();
        REQUIRE(f.service.RevokeLuaScript("a.lua").has_value());
        CHECK(f.service.ListApprovedLuaScriptPaths().empty());
    }
    // No worker runs here, so the failed writes queued no retry; only the notice is left to clear.
    (void)ConfigManager::TakeConfigWriteFailureNotice();
}

TEST_CASE("Revoking a script that moved and changed also drops the older version's approval") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('v2')");
    const std::string otherPath = f.Script("b.lua", "print('v1')");
    const std::string oldSha = smatchet::lua_consent::FingerprintLuaScript("print('v1')");
    ConfigManager::Update([&](TrackerConfig& cfg) {
        cfg.ApprovedLuaScripts = {{"C:/old-install/Scripts/a.lua", oldSha}, {otherPath, oldSha}};
    });

    REQUIRE(f.service.RevokeLuaScript("a.lua").has_value());

    WriteFile(f.scripts.File("a.lua"), "print('v1')"); // the older version comes back
    std::string reason;
    CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
    CHECK(f.service.IsLuaScriptConsented(otherPath, false, reason)); // approved under its own name
}

// The UI keeps one TrackerConfig for the whole session and saves all of it on any settings change.
TEST_CASE("A whole-image Save from before an approve or a revoke does not undo it") {
    Fixture f;
    const std::string path = f.Script("a.lua", "print('a')");
    std::string reason;

    TrackerConfig uiImage = ConfigManager::Load();
    REQUIRE(f.service.ApproveLuaScript("a.lua").has_value());
    uiImage.Domain = "changed-after-approve";
    ConfigManager::Save(uiImage);
    CHECK(ConfigManager::Load().Domain == "changed-after-approve");
    CHECK(ConfigManager::Load().LuaScriptConsentInitialized);
    CHECK(f.service.IsLuaScriptConsented(path, false, reason));

    uiImage = ConfigManager::Load(); // now holds the approval
    REQUIRE(f.service.RevokeLuaScript("a.lua").has_value());
    uiImage.Domain = "changed-after-revoke";
    ConfigManager::Save(uiImage);
    CHECK(ConfigManager::Load().Domain == "changed-after-revoke");
    CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));
    CHECK(f.service.ListApprovedLuaScriptPaths().empty());
}

TEST_CASE("LuaScriptLibraryService approve/revoke reject an unresolvable name, approve an unreadable script") {
    Fixture f;
    const VoidResult badName = f.service.ApproveLuaScript("../x.lua");
    REQUIRE_FALSE(badName.has_value());
    CHECK(badName.error().find("Invalid or unresolvable script name") != std::string::npos);
    CHECK_FALSE(f.service.RevokeLuaScript("../x.lua").has_value());

    const VoidResult missing = f.service.ApproveLuaScript("missing.lua");
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().find("Script could not be read") != std::string::npos);
}

TEST_CASE("LuaScriptLibraryService seeds the scripts present at adoption exactly once") {
    Fixture f;
    const std::string a = f.Script("a.lua", "-- a");
    const std::string b = f.Script("b.lua", "-- b");

    f.service.SeedLuaScriptConsentIfNeeded();
    std::string reason;
    CHECK(f.service.IsLuaScriptConsented(a, false, reason));
    CHECK(f.service.IsLuaScriptConsented(b, false, reason));
    CHECK(ConfigManager::Load().LuaScriptConsentInitialized);

    const std::string c = f.Script("c.lua", "-- c");
    f.service.SeedLuaScriptConsentIfNeeded();
    CHECK_FALSE(f.service.IsLuaScriptConsented(c, false, reason));
    CHECK(f.service.ListApprovedLuaScriptPaths().size() == 2u);
}

TEST_CASE("LuaScriptLibraryService seed does not approve a script revoked before any seed was stored") {
    Fixture f;
    const std::string a = f.Script("a.lua", "-- a");
    REQUIRE_FALSE(ConfigManager::Load().LuaScriptConsentInitialized);
    REQUIRE(f.service.RevokeLuaScript("a.lua").has_value());

    f.service.SeedLuaScriptConsentIfNeeded();
    std::string reason;
    CHECK_FALSE(f.service.IsLuaScriptConsented(a, false, reason));
    CHECK(f.service.ListApprovedLuaScriptPaths().empty());
}

TEST_CASE("LuaScriptLibraryService seed does nothing once an explicit approval settled the boundary") {
    Fixture f;
    const std::string a = f.Script("a.lua", "-- a");
    const std::string b = f.Script("b.lua", "-- b");
    REQUIRE(f.service.ApproveLuaScript("a.lua").has_value());

    f.service.SeedLuaScriptConsentIfNeeded();
    std::string reason;
    CHECK(f.service.IsLuaScriptConsented(a, false, reason));
    CHECK_FALSE(f.service.IsLuaScriptConsented(b, false, reason));
}

TEST_CASE("LuaScriptLibraryService consents everything when the gate is off by config or by env") {
    Fixture f;
    const std::string path = f.Script("a.lua", "-- a");
    std::string reason;

    {
        LuaConsentEnvGuard off("OFF");
        CHECK(f.service.IsLuaScriptConsented(path, true, reason));
    }
    CHECK_FALSE(f.service.IsLuaScriptConsented(path, false, reason));

    ConfigManager::Update([](TrackerConfig& cfg) { cfg.LuaScriptConsentEnforced = false; });
    CHECK(f.service.IsLuaScriptConsented(path, true, reason));
    CHECK(f.deps.ScriptingWindowRequests.load() == 0);
    // With enforcement off, approve still really stores the approval (it is verified against the
    // stored list, not the consent check, which passes anything while enforcement is off).
    REQUIRE(f.service.ApproveLuaScript("a.lua").has_value());
    const std::vector<std::string> listed = f.service.ListApprovedLuaScriptPaths();
    CHECK(std::find(listed.begin(), listed.end(), path) != listed.end());
}

TEST_CASE("LuaScriptLibraryService round-trips Automation.lua and strips CR on read") {
    Fixture f;
    std::string err;
    REQUIRE(f.service.SaveAutomationScriptContent("a\r\nb", err));
    CHECK(f.service.GetAutomationScriptContent() == "a\nb");
}
